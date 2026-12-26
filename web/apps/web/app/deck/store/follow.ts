// Who follows a session's events, and how far each one is. A lost connection is bridged: it asks
// again from the byte it stopped at.
import type { LinkEvent, Output, Problem } from '@web/protocol';
import { problemOf } from './error';
import type { DeckId, FollowSink } from './types';

export interface Batch {
  readonly from: number;
  readonly to: number;
  readonly events: readonly LinkEvent[];
}

interface Follower {
  readonly session: DeckId;
  readonly sink: FollowSink;
  /** The byte it has everything up to; unset before the first answer. */
  at: number | undefined;
  /** Came before the answer that says where they belong. */
  early: Batch[];
  asking: boolean;
}

export interface FollowPort {
  online(session: DeckId): boolean;
  open(session: DeckId, from: number | undefined): Promise<Output<'session.open'>>;
  leave(session: DeckId): void;
}

/** Gone for now; asked again when the relay is back. */
const PASSING: ReadonlySet<string> = new Set(['offline', 'interrupted']);
const isPassing = (why: Problem): boolean => PASSING.has(why.code);

export class Followers {
  readonly #port: FollowPort;
  readonly #all = new Set<Follower>();

  constructor(port: FollowPort) {
    this.#port = port;
  }

  add(session: DeckId, sink: FollowSink): () => void {
    const follower: Follower = { session, sink, at: undefined, early: [], asking: false };
    this.#all.add(follower);
    if (this.#port.online(session)) void this.#open(follower);
    return () => {
      if (!this.#all.delete(follower)) return;
      const others = [...this.#all].some((each) => each.session === session);
      if (!others && this.#port.online(session)) this.#port.leave(session);
    };
  }

  /** Lets go of all of them, and remembers how far each one is. */
  leave(): void {
    for (const session of new Set([...this.#all].map((each) => each.session))) {
      if (this.#port.online(session)) this.#port.leave(session);
    }
  }

  /** The relay is back, or somebody looks again; or it knows this one again. */
  reopen(session?: DeckId): void {
    for (const follower of this.#all) {
      const { session: its } = follower;
      if ((session ?? its) === its && this.#port.online(its)) void this.#open(follower);
    }
  }

  /** A server is back: those that were never answered. The relay goes on with the others itself. */
  retry(): void {
    for (const { at, session } of this.#all) if (at === undefined) this.reopen(session);
  }

  hear(session: DeckId, batch: Batch): void {
    for (const follower of this.#all) {
      if (follower.session === session) this.#give(follower, batch);
    }
  }

  async #open(follower: Follower): Promise<void> {
    if (follower.asking) return;
    follower.asking = true;
    try {
      const { from, todo } = await this.#port.open(follower.session, follower.at);
      follower.asking = false;
      if (!this.#all.has(follower)) return;
      if (from !== follower.at) {
        follower.at = from;
        follower.sink.start(from, todo);
      }
      for (const batch of follower.early.splice(0)) this.#give(follower, batch);
    } catch (error) {
      follower.asking = false;
      const why = problemOf(error);
      if (this.#all.has(follower) && !isPassing(why)) follower.sink.failed?.(why);
    }
  }

  #give(follower: Follower, batch: Batch): void {
    if (follower.asking || follower.at === undefined) {
      follower.early.push(batch);
      return;
    }
    if (batch.from === 0 && follower.at > 0) {
      // A new file: `/clear`, or a lol started again.
      follower.at = 0;
      follower.sink.start(0, []);
    }
    if (batch.to <= follower.at) return;
    if (batch.from !== follower.at) {
      void this.#open(follower);
      return;
    }
    follower.at = batch.to;
    follower.sink.events(batch);
  }
}
