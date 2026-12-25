// What is wrong costs time: after a few, each one doubles the wait, for the address and the user.
import type { Millis } from '@web/protocol';

const FREE = 5;
const FIRST = 2_000;
const LONGEST = 15 * 60_000;
const FORGET = 60 * 60_000;
const MOST = 10_000;

interface Count {
  wrong: number;
  last: Millis;
}

export class Brake {
  private readonly counts = new Map<string, Count>();

  constructor(
    private readonly now: () => Millis,
    private readonly longest: Millis = LONGEST,
  ) {}

  /** Milliseconds until one of these may try again, 0 when it may now. */
  wait(who: readonly string[]): number {
    return Math.max(0, ...who.map((one) => this.waitOf(one)));
  }

  private waitOf(one: string): number {
    const count = this.counts.get(one);
    if (count === undefined || count.wrong < FREE) return 0;
    const pause = Math.min(this.longest, FIRST * 2 ** Math.min(count.wrong - FREE, 20));
    return count.last + pause - this.now();
  }

  wrong(who: readonly string[]): void {
    for (const one of who) {
      const count = this.counts.get(one);
      this.counts.delete(one); // to the end: the oldest are dropped first
      this.counts.set(one, { wrong: (count?.wrong ?? 0) + 1, last: this.now() });
    }
    while (this.counts.size > MOST) {
      const oldest = this.counts.keys().next().value;
      if (oldest === undefined) break;
      this.counts.delete(oldest);
    }
  }

  sweep(): void {
    for (const [one, count] of this.counts) {
      if (this.now() - count.last > FORGET) this.counts.delete(one);
    }
  }
}
