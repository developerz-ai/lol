// Terminals of one relay. Their numbers die with the socket, so each one is attached again when
// the relay is back; tmux then draws the whole screen anew.
import type { Problem } from '@web/protocol';
import { problemOf } from './error';
import type { DeckId, TermHandle, TermSink } from './types';

export interface TermPort {
  /** Whether the relay can be asked for it now. */
  online(session: DeckId): boolean;
  open(session: DeckId, cols: number, rows: number): Promise<{ readonly term: number }>;
  size(term: number, cols: number, rows: number): void;
  /** So many bytes of it are drawn, all together. Rejects when the relay refuses it. */
  seen(term: number, bytes: number): Promise<void>;
  close(term: number): void;
  send(term: number, data: Uint8Array): void;
}

interface Attached {
  readonly session: DeckId;
  readonly sink: TermSink;
  cols: number;
  rows: number;
  term: number | undefined;
  /** Asked for over this connection: open, or on its way. */
  asked: boolean;
  /** One more with each connection: an answer to an older one is not ours any more. */
  turn: number;
  /** Bytes on the screen since it was attached, and from how many on the relay is told. */
  drawn: number;
  tellAt: number;
}

/** What came for a number nobody has yet: the first bytes can overtake the answer that names it. */
interface Early {
  readonly kept: Uint8Array[];
  /** Bytes beyond what is kept. They count as drawn: nobody waits for them. */
  left: number;
}

const MOST_EARLY = 64;
/** The relay is told every so many bytes; docs of `term.seen`. */
const TELL_EVERY = 32 * 1024;

export class Terminals {
  readonly #port: TermPort;
  readonly #all = new Set<Attached>();
  readonly #early = new Map<number, Early>();
  readonly #encoder = new TextEncoder();
  /** Whether this relay wants to know what is drawn; an older one does not. */
  #telling = true;

  constructor(port: TermPort) {
    this.#port = port;
  }

  add(
    session: DeckId,
    size: { readonly cols: number; readonly rows: number },
    sink: TermSink,
  ): TermHandle {
    const one: Attached = {
      session,
      sink,
      ...size,
      term: undefined,
      asked: false,
      turn: 0,
      drawn: 0,
      tellAt: 1,
    };
    this.#all.add(one);
    if (this.#port.online(session)) void this.#open(one);
    return {
      write: (data) => {
        if (one.term === undefined) return;
        this.#port.send(one.term, typeof data === 'string' ? this.#encoder.encode(data) : data);
      },
      // Also when it has that size: of two pages on one shell the one that spoke last decides.
      size: (cols, rows) => {
        one.cols = cols;
        one.rows = rows;
        if (one.term !== undefined) this.#port.size(one.term, cols, rows);
      },
      close: () => {
        this.#all.delete(one);
        if (one.term !== undefined) this.#port.close(one.term);
        one.term = undefined;
      },
    };
  }

  reopen(): void {
    // The page can be quicker: it hears `online` first.
    for (const one of this.#all) {
      if (!one.asked && this.#port.online(one.session)) void this.#open(one);
    }
  }

  /** Lets go of all of them; `reopen` attaches them again. */
  leave(): void {
    for (const one of this.#all) if (one.term !== undefined) this.#port.close(one.term);
    this.lost();
  }

  /** The connection is gone, and the numbers with it. */
  lost(): void {
    this.#early.clear();
    // It may be a newer relay when it comes back.
    this.#telling = true;
    for (const one of this.#all) {
      one.term = undefined;
      one.asked = false;
    }
  }

  data(term: number, bytes: Uint8Array): void {
    const one = this.#of(term);
    if (one !== undefined) {
      this.#give(one, term, bytes);
      return;
    }
    const early = this.#early.get(term) ?? { kept: [], left: 0 };
    if (early.kept.length < MOST_EARLY) early.kept.push(bytes);
    else early.left += bytes.length;
    this.#early.set(term, early);
  }

  #give(one: Attached, term: number, bytes: Uint8Array): void {
    const { turn } = one;
    one.sink.data(bytes, () => {
      // Drawn after the connection was lost: the count is another one by now, and a relay that
      // started again gives the same numbers again.
      if (one.term === term && one.turn === turn) this.#drawn(one, term, bytes.length);
    });
  }

  #drawn(one: Attached, term: number, bytes: number): void {
    one.drawn += bytes;
    if (!this.#telling || one.drawn < one.tellAt) return;
    one.tellAt = one.drawn + TELL_EVERY;
    this.#port.seen(term, one.drawn).catch((error: unknown) => {
      // Anything else passes, or is the end of this terminal alone.
      if (problemOf(error).code === 'invalid') this.#telling = false;
    });
  }

  end(term: number, why?: Problem, code?: number): void {
    const one = this.#of(term);
    this.#early.delete(term);
    if (one === undefined) return;
    this.#all.delete(one);
    one.term = undefined;
    one.sink.end(why, code);
  }

  #of(term: number): Attached | undefined {
    for (const one of this.#all) if (one.term === term) return one;
    return undefined;
  }

  async #open(one: Attached): Promise<void> {
    one.turn += 1;
    one.asked = true;
    const { turn, cols, rows } = one;
    try {
      const { term } = await this.#port.open(one.session, cols, rows);
      if (!this.#all.has(one) || one.turn !== turn) {
        this.#early.delete(term);
        this.#port.close(term);
        return;
      }
      one.term = term;
      one.drawn = 0;
      one.tellAt = 1;
      one.sink.open();
      // It was made larger or smaller meanwhile.
      if (one.cols !== cols || one.rows !== rows) this.#port.size(term, one.cols, one.rows);
      const early = this.#early.get(term);
      this.#early.delete(term);
      if (early === undefined) return;
      one.drawn = early.left;
      for (const bytes of early.kept) this.#give(one, term, bytes);
    } catch (error) {
      if (one.turn !== turn) return;
      const why = problemOf(error);
      const lost = !one.asked || why.code === 'interrupted' || !this.#port.online(one.session);
      one.asked = false;
      // Lost with the connection: `reopen` asks again.
      if (!lost && this.#all.delete(one)) one.sink.end(why);
    }
  }
}
