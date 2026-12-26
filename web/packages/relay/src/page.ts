// One connected page: what goes out to it, and what it has open. A slow phone must not grow the
// relay's memory, so while its socket is full only the latest of each state is kept, and the
// streams behind it are held.
import { type Answer, type Millis, type Push, termFrame } from '@web/protocol';
import type { Flow, Follow, TermEnd, Terminal } from './box/port';
import { refuse } from './problem';
import { turns } from './turns';

/** What of a WebSocket is used here. */
export interface Wire {
  send(data: string | Uint8Array<ArrayBuffer>, compress: boolean): void;
  buffered(): number;
  close(code: number, reason: string): void;
}

/** Bytes waiting in the socket from which on a page counts as slow, and until it does not. */
export const FULL = 512 * 1024;
const LOW = 64 * 1024;
/** Below this, deflate saves nothing, also where it remembers what went before. */
const WORTH = 32;

export interface OpenTerm {
  readonly session: string;
  readonly terminal: Terminal;
}

export class Page {
  readonly follows = new Map<string, Follow>();
  readonly terms = new Map<number, OpenTerm>();
  watching: ReadonlySet<string> = new Set();
  /** What is in front of somebody, once the page has said it. */
  looking: ReadonlySet<string> | null = null;
  private readonly latest = new Map<string, Push>();
  /** The last open of each session: one that a later open or a leave has overtaken is let go. */
  private readonly turns = new Map<string, number>();
  private opens = 0;
  /** Asked for and not yet open: many may be asked for at once. */
  private readonly starting = new Set<number>();
  private held = false;
  private closed = false;
  private numbered = 0;
  private readonly largeTurn = turns(1);
  /** Who waits until the page has read what was sent. */
  private readonly waiters: (() => void)[] = [];
  /** Told with everything that is sent while the socket is full. */
  onFull: () => void = () => {};

  constructor(
    private readonly wire: Wire,
    /** When its token runs out. */
    public until: Millis,
    /** When it came. */
    readonly since: Millis = 0,
  ) {}

  get gone(): boolean {
    return this.closed;
  }

  /** Bytes in the socket that nobody has read. */
  get waiting(): number {
    return this.closed ? 0 : this.wire.buffered();
  }

  get lags(): boolean {
    return this.held && !this.closed;
  }

  get terminals(): number {
    return this.terms.size + this.starting.size;
  }

  /** `key` names what the push is about: a newer one takes the place of one still waiting. */
  push(key: string, push: Push): void {
    if (this.closed) return;
    if (!this.held) {
      this.text(push);
      return;
    }
    this.latest.delete(key);
    this.latest.set(key, push);
  }

  /** A waiting push that something newer already says. */
  drop(key: string): void {
    this.latest.delete(key);
  }

  answer(answer: Answer): void {
    this.text(answer);
  }

  /**
   * An answer that can be megabytes: one after the other, and only once the page has read the last.
   * Else a page that asks for many and reads none makes the relay write them all.
   */
  large<T>(ask: () => Promise<T>): Promise<T> {
    return this.largeTurn(async () => {
      await Bun.sleep(0); // the one before is on its way by then, and counts
      while (this.lags) await new Promise<void>((resolve) => this.waiters.push(resolve));
      if (this.closed) throw refuse('bad_token', 'The page is gone.');
      return ask();
    });
  }

  private wake(): void {
    for (const go of this.waiters.splice(0)) go();
  }

  /** For what is never left out: a stream is held by `pause` instead. */
  stream(push: Push): void {
    this.text(push);
  }

  data(term: number, bytes: Uint8Array): void {
    if (this.closed) return;
    this.wire.send(termFrame(term, bytes), bytes.length >= WORTH);
    this.measure();
  }

  private text(frame: Answer | Push): void {
    if (this.closed) return;
    const text = JSON.stringify(frame);
    this.wire.send(text, text.length >= WORTH);
    this.measure();
  }

  private *flows(): Iterable<Flow> {
    yield* this.follows.values();
    for (const { terminal } of this.terms.values()) yield terminal;
  }

  private measure(): void {
    if (this.wire.buffered() < FULL) return;
    if (!this.held) {
      this.held = true;
      for (const flow of this.flows()) flow.pause();
    }
    this.onFull();
  }

  /** The socket took some of what waited. */
  drained(): void {
    if (!this.held || this.closed || this.wire.buffered() > LOW) return;
    this.held = false;
    const waiting = [...this.latest];
    this.latest.clear();
    // One of these may fill it again: `push` then keeps the rest.
    for (const [key, push] of waiting) this.push(key, push);
    if (this.held) return;
    for (const flow of this.flows()) flow.resume();
    this.wake();
  }

  /** A flow that starts while the page is slow starts held. */
  private begin(flow: Flow): void {
    if (this.closed) flow.close();
    else if (this.held) flow.pause();
  }

  /** Before the box is asked to follow: what `follow` is told. The one open until now ends. */
  turn(session: string): number {
    this.unfollow(session);
    this.opens += 1;
    this.turns.set(session, this.opens);
    return this.opens;
  }

  /** The box refused that open. */
  giveUp(session: string, turn: number): void {
    if (this.turns.get(session) === turn) this.turns.delete(session);
  }

  follow(session: string, turn: number, follow: Follow): void {
    if (this.turns.get(session) !== turn) {
      follow.close();
      return;
    }
    this.follows.set(session, follow);
    this.begin(follow);
  }

  unfollow(session: string): void {
    this.follows.get(session)?.close();
    this.follows.delete(session);
    this.turns.delete(session);
  }

  /** The number of a terminal that starts: `attach` or `detach` follows. */
  nextTerm(): number {
    this.numbered += 1;
    this.starting.add(this.numbered);
    return this.numbered;
  }

  attach(term: number, open: OpenTerm): void {
    this.starting.delete(term);
    this.terms.set(term, open);
    this.begin(open.terminal);
  }

  detach(term: number): void {
    this.starting.delete(term);
    this.terms.get(term)?.terminal.close();
    this.terms.delete(term);
  }

  /** The terminal ended by itself. */
  ended(term: number, how: TermEnd = {}): void {
    this.terms.delete(term);
    this.stream({ t: 'term.end', term, ...how });
  }

  /** Whether somebody looks at this session here. */
  sees(session: string): boolean {
    // A terminal stays open for a while after it was left, and so does all of a page behind another.
    if (this.looking !== null) return this.looking.has(session);
    if (this.follows.has(session)) return true;
    for (const open of this.terms.values()) if (open.session === session) return true;
    return false;
  }

  /** A session or its box is gone. */
  forget(isGone: (session: string) => boolean): void {
    for (const session of [...this.turns.keys()]) if (isGone(session)) this.unfollow(session);
    for (const [term, open] of [...this.terms]) {
      if (!isGone(open.session)) continue;
      open.terminal.close();
      this.ended(term);
    }
  }

  /** The socket is closed: everything it had open is let go. */
  end(): void {
    if (this.closed) return;
    this.closed = true;
    for (const flow of this.flows()) flow.close();
    this.follows.clear();
    this.terms.clear();
    this.latest.clear();
    this.wake();
  }

  close(code: number, reason: string): void {
    this.wire.close(code, reason);
    this.end();
  }
}
