import { existsSync } from 'node:fs';
import { basename } from 'node:path';
import { v7 as uuidv7 } from 'uuid';
import { AppError, diagnosticError, type ErrorCode } from '../../../shared/errors';
import { recordingPath } from '../../config/paths';
import { type Database, db, orm } from '../database';
import {
  enqueueInteraction,
  getPendingInteractionCount,
  type InteractionEvent,
  releaseInteraction,
  reserveInteraction,
} from '../interactions';
import { publish } from '../signals';
import { EarlyTranscription } from './early-transcription';
import type { AudioMessage } from './validation';
import { Recording } from './wav';

export type RecordingEvent =
  | { type: 'started'; id: string }
  | { type: 'saved'; samples: number; recordOnly?: true }
  | { type: 'aborted' }
  | InteractionEvent;

type ActiveRecording = {
  id: string;
  wav: Recording;
  receiveStartedAt: number;
  recordOnly: boolean;
  early?: EarlyTranscription;
};
type InteractionIdentity = {
  id: string;
  userId: string;
  deviceId: string;
  startedAt: Date;
  inputAudioKey: string;
};

type AbortReason = NonNullable<Extract<AudioMessage, { type: 'abort' }>['reason']>;
const CAPTURE_ERRORS: Record<AbortReason, ErrorCode> = {
  'microphone overflow': 'microphone_overflow',
  'invalid microphone input': 'microphone_input_error',
  'oversized microphone frame': 'microphone_input_error',
  'invalid touch input': 'touch_input_error',
  'Wi-Fi lost': 'recording_connection_lost',
  'server disconnected': 'recording_connection_lost',
  'send failed': 'recording_send_failed',
  'time limit': 'recording_time_limit',
  'network queue full': 'recording_buffer_full',
  'queue full at start': 'recording_buffer_full',
  'queue full at end': 'recording_buffer_full',
  'queue full at wake': 'recording_buffer_full',
  'queue full when pausing connection': 'recording_buffer_full',
};

export class RecordingSession {
  private active?: ActiveRecording;
  private idle?: NodeJS.Timeout;
  private deadline?: NodeJS.Timeout;

  constructor(
    private readonly notify: (event: RecordingEvent) => void,
    private readonly onTimeout: (reason: string) => void,
  ) {}

  async receive(message: AudioMessage, receivedAt = performance.now()) {
    if (Buffer.isBuffer(message)) {
      if (!this.active) throw new AppError('invalid_audio_message', 'Audio without start');
      this.active.wav.append(message);
      this.active.early?.append(message, this.active.wav);
      this.resetIdleTimer();
      return;
    }
    switch (message.type) {
      case 'start':
        return this.start(message, receivedAt);
      case 'end':
        return this.finish(message.samples, receivedAt);
      case 'abort': {
        const reason = message.reason
          ? `${CAPTURE_ERRORS[message.reason]}: ${message.reason}`
          : 'ESP32 reported lost samples';
        await this.abort(reason, receivedAt);
        this.notify({ type: 'aborted' });
      }
    }
  }

  async abort(reason: string, receivedAt = performance.now()) {
    if (!this.active) return;
    const id = this.active.id;
    await this.finalize('incomplete', receivedAt, reason);
    console.log(`Incomplete recording: ${id} (${reason})`);
  }

  private async start(
    { userId, deviceId, sampleRate }: Extract<AudioMessage, { type: 'start' }>,
    receiveStartedAt: number,
  ) {
    if (this.active) throw new AppError('invalid_audio_message', 'Duplicate start');
    const id = uuidv7();
    const startedAt = new Date();
    const timestamp = startedAt.toISOString();
    const safeTimestamp = timestamp.replace(/[:.]/g, '-');
    const basePath = recordingPath(`${safeTimestamp}-${id}`);
    const inputAudioKey = `${safeTimestamp}-${id}.partial`;
    const identity = { id, userId, deviceId, startedAt, inputAudioKey };
    const create = createInteraction.bind(null, identity);
    const marker = recordingPath('.record-only');
    const recordOnly = existsSync(marker);
    if (!recordOnly) reserveInteraction(id);
    try {
      await db.transaction(create);
    } catch (error) {
      releaseInteraction(id);
      throw error;
    }
    try {
      const wav = new Recording(basePath, sampleRate);
      const early =
        sampleRate === 16000 &&
        !recordOnly &&
        process.env.WHISPER_EARLY_START !== '0' &&
        getPendingInteractionCount() === 1
          ? new EarlyTranscription()
          : undefined;
      this.active = { id, wav, receiveStartedAt, recordOnly, early };
    } catch (error) {
      releaseInteraction(id);
      const message = String(error);
      const finishedAt = new Date();
      await orm.Interaction.select('id').where({ id }).update({
        status: 'failed',
        error: message,
        finishedAt,
      });
      publish('interaction.updated', { id });
      throw error;
    }
    publish('interaction.updated', { id });
    this.resetIdleTimer();
    this.deadline = setTimeout(() => this.onTimeout('Recording time limit'), 125_000);
    console.log(`● RECORD ${id}${recordOnly ? ' (record only)' : ''}`);
    this.notify({ type: 'started', id });
  }

  private async finish(samples: number, receivedAt: number) {
    if (!this.active) throw new AppError('invalid_audio_message', 'End without start');
    const { id, wav, recordOnly, early } = this.active;
    if (samples !== wav.bytes / 2)
      throw new AppError('invalid_audio_message', 'Audio sample count mismatch');
    if (!wav.bytes) throw new AppError('invalid_audio_message', 'Empty recording');
    const status = recordOnly ? 'complete' : 'processing';
    const audio = await this.finalize(status, receivedAt);
    const duration = (samples / wav.sampleRate).toFixed(2);
    console.log(`Audio received (${duration} s of audio): ${id}`);
    if (recordOnly) {
      this.notify({ type: 'saved', samples, recordOnly: true });
      return;
    }
    const draft = early?.finish();
    enqueueInteraction(id, { ...audio, draft }, this.notify);
    this.notify({ type: 'saved', samples });
  }

  private async finalize(
    status: 'processing' | 'complete' | 'incomplete',
    receivedAt: number,
    reason?: string,
  ) {
    const active = this.active;
    if (!active) throw new Error('No active recording');
    const durationMs = Math.round(receivedAt - active.receiveStartedAt);
    console.log(`Voice timing [${active.id}] audio_receive=${durationMs} ms`);
    const interaction = orm.Interaction.select('id').where({ id: active.id });
    try {
      const complete = status !== 'incomplete';
      if (!complete) active.early?.cancel();
      const audio = active.wav.finish(complete);
      const inputAudioKey = basename(audio.path);
      const finishedAt = status === 'processing' ? undefined : new Date();
      await interaction.update({
        status,
        inputAudioKey,
        error: reason,
        finishedAt,
      });
      if (!complete) releaseInteraction(active.id);
      publish('interaction.updated', { id: active.id });
      return audio;
    } catch (error) {
      active.early?.cancel();
      releaseInteraction(active.id);
      const message = diagnosticError(error);
      const inputAudioKey = basename(active.wav.path);
      const finishedAt = new Date();
      await interaction.update({ status: 'failed', inputAudioKey, error: message, finishedAt });
      publish('interaction.updated', { id: active.id });
      throw error;
    } finally {
      clearTimeout(this.idle);
      clearTimeout(this.deadline);
      this.active = undefined;
    }
  }

  private resetIdleTimer() {
    clearTimeout(this.idle);
    this.idle = setTimeout(() => this.onTimeout('Audio idle timeout'), 10_000);
  }
}

async function createInteraction(identity: InteractionIdentity, tx: Pick<Database, 'orm'>) {
  const { id, userId, deviceId, startedAt, inputAudioKey } = identity;
  const orm = tx.orm.public;
  const user = await orm.User.select('id').first({ id: userId });
  if (!user) throw new AppError('invalid_audio_message', 'Unregistered deviceId or userId');
  const device = await orm.Device.select('id').where({ id: deviceId }).update({
    lastSeenAt: startedAt,
  });
  if (!device) throw new AppError('invalid_audio_message', 'Unregistered deviceId or userId');
  await orm.Interaction.select('id').create({
    id,
    deviceId,
    userId,
    startedAt,
    inputAudioKey,
    status: 'recording',
  });
}
