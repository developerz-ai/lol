// What the lols say that somebody runs by hand in a terminal, as far as this relay has seen it
// change: how one stood when its terminal was first looked at is news to nobody.
import type { Session, SessionState } from '@web/protocol';
import { ATTENTION } from './view';

export type Said = Pick<Session, 'state' | 'changedAt' | 'unseen'>;

export class Told {
  readonly #all = new Map<string, Said>();

  /**
   * `null`: there is none in it, or not any more. `isKnown`: the terminal was here before the lol,
   * which may have ended a short run before it was first asked: that is news.
   */
  hear(id: string, state: SessionState | null, began: number, isKnown = false): void {
    const before = this.#all.get(id);
    if (state === null) this.#all.delete(id);
    else if (before === undefined && !isKnown) {
      this.#all.set(id, { state, changedAt: began, unseen: false });
    } else if (before?.state !== state) {
      this.#all.set(id, { state, changedAt: Date.now(), unseen: ATTENTION.has(state) });
    }
  }

  of(id: string): Said | undefined {
    return this.#all.get(id);
  }

  seen(id: string): boolean {
    const said = this.#all.get(id);
    if (said !== undefined) this.#all.set(id, { ...said, unseen: false });
    return said !== undefined;
  }
}
