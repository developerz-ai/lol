// lol's events, from a file on the box to a page: from any byte, and over a lost connection without
// one twice or one missing, as each line's place in the file is known here.
import type { LinkEvent, TodoItem } from '@web/protocol';
import { refuse } from '../problem';
import type { Budget } from './bounds';
import { makeLines } from './lines';
import type { EventSink, Follow } from './port';
import { readEvent, readTodo } from './read';
import common from './scripts/common.sh' with { type: 'text' };
import earlierScript from './scripts/earlier.sh' with { type: 'text' };
import followScript from './scripts/follow.sh' with { type: 'text' };
import type { Line, Pipe } from './ssh/line';

/** What a page gets first, and at each step back. */
const PAGE = 400_000;
/** lol cuts what is long; the longest is what somebody typed, and that has a megabyte at most. */
const MAX_LINE = 1.25 * 1024 * 1024;
/** One line costs more than its bytes: it is parsed. */
const PER_LINE = 200;

const readAll = (lines: readonly string[]): LinkEvent[] =>
  lines.flatMap((line) => readEvent(line) ?? []);

/** What follow.sh ends with when there is no such session. */
const NOT_THERE = 3;

/** Why it ended before it said anything. */
const whyEnded = (code: number | null): Error => {
  if (code === null) return refuse('offline', 'The connection to the server was lost.');
  if (code === NOT_THERE) return refuse('not_found', 'This session is not there any more.');
  return refuse('box_failed', 'The server ended what reads this session.', 'Try it again.');
};

export interface FollowOptions {
  /** The box does not send any more, and `connect` goes on from where it was. */
  readonly lost?: () => void;
  /** What all that is followed there may bring: a run that writes more is read more slowly. */
  readonly budget?: Budget;
  /** Once, when it is closed. */
  readonly left?: () => void;
}

export class Following implements Follow {
  readonly #line: Line;
  readonly #id: string;
  readonly #sink: EventSink;
  readonly #options: FollowOptions;
  /** It has had its share for now. */
  #waits: ReturnType<typeof setTimeout> | undefined;
  #connecting = false;
  #pipe: Pipe | null = null;
  #paused = false;
  #closed = false;
  #began = false;
  /** The byte the next line starts at; `null` until the box has said where the last part begins. */
  #at: number | null;
  from = 0;
  todo: readonly TodoItem[] = [];

  constructor(
    line: Line,
    id: string,
    from: number | undefined,
    sink: EventSink,
    options: FollowOptions = {},
  ) {
    this.#options = options;
    this.#line = line;
    this.#id = id;
    this.#sink = sink;
    this.#at = from ?? null;
  }

  /** Begins, or goes on after the connection came back. Resolves when the box has said from where. */
  async connect(): Promise<void> {
    if (this.#connecting || this.#pipe !== null || this.#closed) return;
    this.#connecting = true;
    try {
      await this.#connect();
    } finally {
      this.#connecting = false;
    }
  }

  async #connect(): Promise<void> {
    const started = Promise.withResolvers<void>();
    const lines = makeLines(MAX_LINE);
    let head: string[] | null = [];
    const pipe = await this.#line.pipe(
      common + followScript,
      [this.#id, this.#at === null ? '' : String(this.#at), String(PAGE)],
      {
        data: (bytes) => {
          if (this.#closed) return;
          const fed = lines.feed(bytes);
          this.#slow(this.#options.budget?.take(bytes.length + PER_LINE * fed.lines.length) ?? 0);
          let got = fed.lines;
          let size = fed.bytes;
          if (head !== null) {
            const missing = 2 - head.length;
            for (const line of got.slice(0, missing)) size -= Buffer.byteLength(line) + 1;
            head.push(...got.slice(0, missing));
            got = got.slice(missing);
            if (head.length < 2) return;
            this.#at = Number(head[0]);
            if (!this.#began) {
              this.#began = true;
              this.from = this.#at;
              this.todo = readTodo(head[1] ?? '');
            }
            head = null;
            started.resolve();
          }
          if (size === 0) return;
          const from = this.#at ?? 0;
          this.#at = from + size;
          this.#sink.events(from, this.#at, readAll(got));
        },
        end: (code) => {
          this.#pipe = null;
          if (head === null && !this.#closed) this.#options.lost?.();
          started.reject(whyEnded(code));
        },
      },
    );
    // It may be over before anybody waits for it: that is no unhandled error.
    started.promise.catch(() => undefined);
    if (this.#closed) return pipe.close();
    this.#pipe = pipe;
    if (this.#paused || this.#waits !== undefined) pipe.pause();
    await started.promise;
  }

  /** The box waits then, with its own disk behind it, and not the relay with its memory. */
  #slow(ms: number): void {
    if (ms === 0 || this.#waits !== undefined) return;
    this.#pipe?.pause();
    this.#waits = setTimeout(() => {
      this.#waits = undefined;
      if (!this.#paused) this.#pipe?.resume();
    }, ms);
  }

  pause(): void {
    this.#paused = true;
    this.#pipe?.pause();
  }

  resume(): void {
    this.#paused = false;
    if (this.#waits === undefined) this.#pipe?.resume();
  }

  close(): void {
    if (this.#closed) return;
    this.#closed = true;
    this.#options.left?.();
    clearTimeout(this.#waits);
    this.#pipe?.close();
    this.#pipe = null;
  }
}

/** One page of events that end before byte `before`. */
export const earlier = async (
  line: Pick<Line, 'run'>,
  id: string,
  before: number,
  budget?: Budget,
): Promise<{ readonly from: number; readonly events: readonly LinkEvent[] }> => {
  const wait = budget?.take(0) ?? 0;
  if (wait > 0) await new Promise((resolve) => setTimeout(resolve, wait));
  const args = [id, String(Math.max(0, Math.trunc(before))), String(PAGE)];
  const ran = await line.run(common + earlierScript, { args, max: PAGE + MAX_LINE });
  budget?.take(ran.out.length);
  if (ran.code !== 0) throw refuse('not_found', 'This session has said nothing yet.');
  const end = ran.out.indexOf('\n');
  return {
    from: Number(ran.out.slice(0, end)),
    events: readAll(ran.out.slice(end + 1).split('\n')),
  };
};
