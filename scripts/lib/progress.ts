// What a step says while it runs: a cold build is many minutes, and silence reads as a hang. In a
// terminal one line, drawn over itself; to a pipe (an agent, a log) a line after one minute, then
// after 2, 4, 8, …: a first build of a quarter of an hour is told in four.

import { printable } from './terminal';

/** How often the line is looked at. */
const TICK_MS = 250;

/** A step without a terminal that takes longer says how far it is and where its output goes. */
const SLOW_MS = 60_000;

/** A line without an end is kept this far: more is a file on stdout, not something to show. */
const MAX_LINE = 4096;

/** What tells how far a command is: ninja's lines, and among vcpkg's many those of a new package. */
const COUNTED = /^(?:\[\d+\/\d+\]|Installing \d+\/\d+ )/;

/** Files built before their rate says anything of the rest. */
const RATE_FROM = 20;

/** Back to the start of the line, and empty it. */
const CLEAR = '\r\x1b[K';

export interface ProgressOptions {
  /** The terminal's width; 0 when nobody watches. */
  readonly columns: number;
  readonly write: (text: string) => void;
  readonly now?: () => number;
}

const spent = (ms: number): string => {
  const s = Math.floor(ms / 1000);
  return s < 60 ? `${s}s` : `${Math.floor(s / 60)}m${s % 60}s`;
};

/** How long ninja's rest takes at the rate so far. Low rather than high: the tests come last, and
 * take longer each (a first build of 643 steps: 8 minutes told after one, 13 in the end). */
const left = (newest: string, ms: number): string => {
  const [, done, all] = /^\[(\d+)\/(\d+)\]/.exec(newest) ?? [];
  const [n, total] = [Number(done), Number(all)];
  if (!(n >= RATE_FROM && n < total)) return '';
  return `, ${Math.ceil((ms * (total - n)) / n / 60_000)}m left at this rate`;
};

export class Progress implements Disposable {
  private readonly decoder = new TextDecoder();
  private readonly now: () => number;
  private readonly started: number;
  private readonly timer: ReturnType<typeof setInterval>;
  private rest = '';
  private newest = '';
  private shown = '';
  private sayAt = SLOW_MS;

  constructor(
    private readonly step: string,
    private readonly log: string,
    private readonly o: ProgressOptions,
  ) {
    this.now = o.now ?? (() => performance.now());
    this.started = this.now();
    this.timer = setInterval(() => this.tick(), TICK_MS);
  }

  /** The command's output as it comes. */
  push(chunk: Uint8Array): void {
    const lines = (this.rest + this.decoder.decode(chunk, { stream: true })).split('\n');
    this.rest = (lines.pop() ?? '').slice(-MAX_LINE);
    const counted = lines.findLast((l) => COUNTED.test(l));
    if (counted !== undefined) this.newest = counted;
    else if (!COUNTED.test(this.newest))
      this.newest = lines.findLast((l) => l.trim() !== '') ?? this.newest;
  }

  tick(): void {
    const ms = this.now() - this.started;
    const newest = printable(this.newest).trim();
    const time = `${spent(ms)}${left(newest, ms)}`;
    if (this.o.columns > 0) {
      const line = `  ${this.step} ${time}${newest === '' ? '' : ` · ${newest}`}`;
      const cut = line.slice(0, this.o.columns - 1);
      if (cut !== this.shown) this.o.write(CLEAR + cut);
      this.shown = cut;
    } else if (ms >= this.sayAt) {
      while (ms >= this.sayAt) this.sayAt *= 2;
      this.o.write(
        `  ${this.step}: still at it after ${time}${newest === '' ? '' : ` · ${newest}`} · log ${this.log}\n`,
      );
    }
  }

  [Symbol.dispose](): void {
    clearInterval(this.timer);
    if (this.o.columns > 0 && this.shown !== '') this.o.write(CLEAR);
  }
}
