// What a step says while it runs: a cold build is many minutes, and silence reads as a hang. In a
// terminal one line, drawn over itself; to a pipe (an agent, a log) a single line once it is slow.

import { printable } from './terminal';

/** How often the line is looked at. */
const TICK_MS = 250;

/** A step without a terminal that takes longer says where its output goes. */
const SLOW_MS = 60_000;

/** A line without an end is kept this far: more is a file on stdout, not something to show. */
const MAX_LINE = 4096;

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

export class Progress implements Disposable {
  private readonly decoder = new TextDecoder();
  private readonly now: () => number;
  private readonly started: number;
  private readonly timer: ReturnType<typeof setInterval>;
  private rest = '';
  private newest = '';
  private shown = '';

  constructor(
    private readonly step: string,
    private readonly log: string,
    private readonly o: ProgressOptions,
  ) {
    this.now = o.now ?? (() => performance.now());
    this.started = this.now();
    this.timer = setInterval(() => this.tick(), TICK_MS);
  }

  /** The command's output as it comes: ninja's, ctest's and vcpkg's lines all begin with a count. */
  push(chunk: Uint8Array): void {
    const lines = (this.rest + this.decoder.decode(chunk, { stream: true })).split('\n');
    this.rest = (lines.pop() ?? '').slice(-MAX_LINE);
    this.newest = lines.findLast((l) => l.trim() !== '') ?? this.newest;
  }

  tick(): void {
    const ms = this.now() - this.started;
    const newest = printable(this.newest).trim();
    if (this.o.columns > 0) {
      const line = `  ${this.step} ${spent(ms)}${newest === '' ? '' : ` · ${newest}`}`;
      const cut = line.slice(0, this.o.columns - 1);
      if (cut !== this.shown) this.o.write(CLEAR + cut);
      this.shown = cut;
    } else if (ms >= SLOW_MS && this.shown === '') {
      this.shown = `  ${this.step}: still at it after ${spent(ms)}${newest === '' ? '' : `, ${newest}`} · log ${this.log}\n`;
      this.o.write(this.shown);
    }
  }

  [Symbol.dispose](): void {
    clearInterval(this.timer);
    if (this.o.columns > 0 && this.shown !== '') this.o.write(CLEAR);
  }
}
