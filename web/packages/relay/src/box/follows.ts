// The sessions of a box that pages look at: each goes on by itself after a lost connection.
import { problemIn, refuse } from '../problem';
import type { Share } from './bounds';
import { earlier, Following } from './events';
import type { EventSink, Follow } from './port';
import type { Line } from './ssh/line';

export class Follows {
  readonly #open = new Set<Following>();

  constructor(
    private readonly line: Line,
    private readonly share: Share,
    /** Before one that was ended over there is begun again. */
    private readonly againMs: number,
  ) {}

  async open(id: string, from: number | undefined, sink: EventSink): Promise<Follow> {
    const giveBack = this.share.follow();
    if (giveBack === null) {
      throw refuse('busy', 'Too many sessions are open in your pages. Close one first.');
    }
    const follow: Following = new Following(this.line, id, from, sink, {
      lost: () => this.#again(follow),
      budget: this.share.events,
      left: () => {
        giveBack();
        this.#open.delete(follow);
      },
    });
    try {
      await follow.connect();
    } catch (error) {
      follow.close();
      throw error;
    }
    this.#open.add(follow);
    return follow;
  }

  earlier(id: string, before: number): ReturnType<typeof earlier> {
    return this.share.use(() => earlier(this.line, id, before, this.share.events));
  }

  #again(follow: Following): void {
    setTimeout(() => this.#go(follow), this.againMs);
  }

  #go(follow: Following): void {
    follow.connect().catch((error: unknown) => {
      // Offline again: the next connection goes on with it. On this one nobody else would, and its
      // page would wait for ever: a server short of memory kills more than once.
      if (this.line.up && problemIn(error)?.code !== 'not_found') this.#again(follow);
    });
  }

  /** The box is back. */
  resume(): void {
    for (const follow of this.#open) this.#go(follow);
  }

  close(): void {
    for (const follow of this.#open) follow.close();
  }
}
