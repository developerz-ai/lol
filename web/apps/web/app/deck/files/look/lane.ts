// How fast a window may ask for parts of files. Everything of a page goes over one connection, so a
// letter typed in a terminal waits behind the part that is on its way: two parts at most are, and
// each is as large as the line takes in a moment.

const LEAST = 16 * 1024;
const MOST = 256 * 1024;
const FIRST = 64 * 1024;
const AT_ONCE = 2;
/** What a part may take longer than the quickest one: less, and the next one is larger. */
const EASY_MS = 60;
const SLOW_MS = 180;

export class Lane {
  #part = FIRST;
  #quickest = Number.POSITIVE_INFINITY;
  #busy = 0;
  readonly #waiting: (() => void)[] = [];

  constructor(private readonly now: () => number = () => performance.now()) {}

  /** Bytes to ask for next. */
  get part(): number {
    return this.#part;
  }

  /** Does `job` when there is a place, one after the other in the order they came. */
  async run<T>(job: () => Promise<T>): Promise<T> {
    if (this.#busy < AT_ONCE) this.#busy += 1;
    else await new Promise<void>((go) => this.#waiting.push(go));
    try {
      return await job();
    } finally {
      const next = this.#waiting.shift();
      if (next === undefined) this.#busy -= 1;
      else next();
    }
  }

  /** The same, for a part of `bytes`, which tells how large the next one may be. */
  async timed<T>(bytes: number, job: () => Promise<T>): Promise<T> {
    const began = this.now();
    const done = await job();
    const took = this.now() - began;
    this.#quickest = Math.min(this.#quickest, took);
    const longer = took - this.#quickest;
    if (longer > SLOW_MS) this.#part = Math.max(LEAST, this.#part / 2);
    else if (longer < EASY_MS && bytes >= this.#part) this.#part = Math.min(MOST, this.#part * 2);
    return done;
  }
}
