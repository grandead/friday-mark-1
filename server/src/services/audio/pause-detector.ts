// One 20 ms window of mono 16 kHz PCM16. Keep partial windows across WS messages.
const WINDOW = 320;
const QUIET_POWER = 64 ** 2;
const MIN_ACTIVE_WINDOWS = 10;
const PAUSE_WINDOWS = 35;

export class PauseDetector {
  private samples = 0;
  private power = 0;
  private activeWindows = 0;
  private quietWindows = 0;
  revision = 0;

  append(pcm: Buffer) {
    for (let i = 0; i < pcm.length; i += 2) {
      this.power += pcm.readInt16LE(i) ** 2;
      if (++this.samples === WINDOW) {
        if (this.power >= QUIET_POWER * WINDOW) {
          this.revision++;
          this.activeWindows++;
          this.quietWindows = 0;
        } else {
          this.quietWindows++;
        }
        this.samples = 0;
        this.power = 0;
      }
    }
  }

  get paused() {
    return (
      this.activeWindows >= MIN_ACTIVE_WINDOWS &&
      this.quietWindows >= PAUSE_WINDOWS &&
      this.power <= QUIET_POWER * this.samples
    );
  }
}
