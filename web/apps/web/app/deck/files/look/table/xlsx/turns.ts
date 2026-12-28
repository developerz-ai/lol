// A file is read on the thread of the page. How long a part of it takes depends on what is in it and not
// on how much it is, so the clock is asked: small files can hold much work.
import type { Still } from '../../still';

/** In milliseconds: nobody sees that the page stands still for so long. */
const MOST_HELD = 30;

export class Turns {
  #since = performance.now();

  constructor(private readonly still: Still) {}

  get isDue(): boolean {
    return performance.now() - this.#since > MOST_HELD;
  }

  /** The page has its turn; nothing goes on after its window is closed. */
  async take(): Promise<void> {
    await this.still(new Promise((go) => setTimeout(go)));
    this.#since = performance.now();
  }
}
