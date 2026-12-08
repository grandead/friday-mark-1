// Replay complete native board WAVs at microphone speed; this only calls STT.
import { readFile } from 'node:fs/promises';
import { basename } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { EarlyTranscription } from '../src/services/audio/early-transcription';
import { wavHeader } from '../src/services/audio/wav';
import { transcribe } from '../src/services/stt';

const RATE = 16000;
const PACKET = 3072 * 2;

class ReplayRecording {
  bytes = 0;
  constructor(readonly pcm: Buffer) {}
  snapshot() {
    const header = wavHeader(this.bytes, RATE);
    const prefix = this.pcm.subarray(0, this.bytes);
    return Buffer.concat([header, prefix]);
  }
}

async function replay(path: string) {
  const full = await readFile(path);
  const pcm = full.subarray(44);
  const header = wavHeader(pcm.length, RATE);
  const original = full.subarray(0, 44);
  if (!header.equals(original)) throw new Error('Expected native 16 kHz board WAV');
  const recording = new ReplayRecording(pcm);
  const early = new EarlyTranscription();
  const start = performance.now();
  for (let i = 0; i < pcm.length; i += PACKET) {
    const end = Math.min(i + PACKET, pcm.length);
    const deadline = start + (end / (2 * RATE)) * 1000;
    const remaining = deadline - performance.now();
    const delay = Math.max(0, remaining);
    await sleep(delay);
    recording.bytes = end;
    const chunk = pcm.subarray(i, end);
    early.append(chunk, recording);
  }
  const ended = performance.now();
  const candidate = await early.finish();
  const text = candidate ?? (await transcribe(full));
  const afterEnd = performance.now() - ended;
  const fullStart = performance.now();
  const baseline = await transcribe(full);
  const fullMs = performance.now() - fullStart;
  const result = {
    file: basename(path),
    attempts: early.attempts,
    reused: candidate !== undefined,
    baseline,
    text,
    exact: text === baseline,
    fullMs: Math.round(fullMs),
    afterEndMs: Math.round(afterEnd),
    gainMs: Math.round(fullMs - afterEnd),
  };
  const line = JSON.stringify(result);
  console.log(line);
}

const paths = process.argv.slice(2);
if (!paths.length) throw new Error('Pass paths to complete 16 kHz input WAV files');
// Warm the same model for both arms. Never send these transcripts to the assistant.
const warmup = await readFile(paths[0]);
await transcribe(warmup);
for (const path of paths) await replay(path);
