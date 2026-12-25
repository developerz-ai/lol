import type { Millis } from '@web/protocol';

/** So much at once, and so much a second after that. */
export class Budget {
  private left: number;
  private at: Millis;

  constructor(
    private readonly atOnce: number,
    private readonly aSecond: number,
    private readonly now: () => Millis,
  ) {
    this.left = atOnce;
    this.at = now();
  }

  /** What does not fit takes nothing, so that something small still may. */
  take(amount: number): boolean {
    const now = this.now();
    this.left = Math.min(this.atOnce, this.left + ((now - this.at) / 1000) * this.aSecond);
    this.at = now;
    if (amount > this.left) return false;
    this.left -= amount;
    return true;
  }
}
