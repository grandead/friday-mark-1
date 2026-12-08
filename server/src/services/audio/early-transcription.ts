import { transcribe } from '../stt';
import { PauseDetector } from './pause-detector';
import type { Recording } from './wav';

export class EarlyTranscription {
  private readonly gate = new PauseDetector();
  private readonly controller = new AbortController();
  private draft?: Promise<string | undefined>;
  private revision = -1;
  private running = false;
  attempts = 0;

  append(pcm: Buffer, recording: Pick<Recording, 'snapshot'>) {
    this.gate.append(pcm);
    if (
      !this.gate.paused ||
      this.running ||
      this.attempts >= 2 ||
      this.revision === this.gate.revision
    )
      return;
    this.revision = this.gate.revision;
    this.attempts++;
    this.running = true;
    const wav = recording.snapshot();
    this.draft = this.recognize(wav);
  }

  finish() {
    if (this.gate.paused && this.revision === this.gate.revision) return this.draft;
    this.cancel();
  }

  cancel() {
    this.controller.abort();
  }

  private async recognize(wav: Buffer) {
    try {
      const text = await transcribe(wav, this.controller.signal);
      return text || undefined;
    } catch {
      // The final recording can still use the ordinary transcription path.
      return undefined;
    } finally {
      this.running = false;
    }
  }
}
