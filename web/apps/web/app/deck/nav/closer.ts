// Closing a terminal, from its tab, its row in the sidebar or by a key: at once while it stands at
// its prompt, after a question while something runs in it or nobody can tell.
import { createContext, createEffect, createSignal, untrack, useContext } from 'solid-js';
import type { Toasts } from '../parts/toast';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';

export interface Closing {
  readonly name: string;
  /** Not started from here: an editor may hang on it. */
  readonly theirs: boolean;
  /** Done when it is closed, where that is waited for. */
  readonly run: () => Promise<unknown> | undefined;
}

export interface Closer {
  /** A line went to it: something may run in it by now. */
  told(id: DeckId): void;
  /** `run`: what the page it is on does then, where there is one. */
  close(id: DeckId, name: string, run?: Closing['run']): void;
  /** Ends it on its server. */
  end(id: DeckId): Promise<void>;
  /** What waits for an answer. */
  asks(): Closing | undefined;
  answered(): void;
}

/** The next look at the server may have begun before the line went there. */
const LOOKS = 2;

export const createCloser = (deck: Deck, toast: Pick<Toasts, 'fail'>): Closer => {
  const [asks, setAsks] = createSignal<Closing | undefined>();
  /** How often each server was looked at, and after which look one knows what a line started. */
  let looks: ReadonlyMap<DeckId, { readonly at: number; readonly count: number }> = new Map();
  const sureAt = new Map<DeckId, number>();
  const seen = (box: DeckId | undefined): number => looks.get(box ?? '')?.count ?? 0;
  createEffect(
    () => deck.boxIds().map((box) => ({ box, at: deck.vitals(box)?.at ?? 0 })),
    (all) => {
      looks = new Map(
        all.map(({ box, at }) => {
          const { at: last, count = 0 } = looks.get(box) ?? {};
          return [box, { at, count: last === at ? count : count + 1 }];
        }),
      );
      for (const id of sureAt.keys())
        if (untrack(() => deck.session(id)) === undefined) sureAt.delete(id);
    },
  );
  /** Those that are not ours and somebody said yes to, by when they began. */
  const meant = new Map<DeckId, number>();

  const end = async (id: DeckId): Promise<void> => {
    const startedAt = meant.get(id);
    meant.delete(id);
    try {
      await deck.call(id, 'session.close', { session: id, startedAt });
    } catch (error) {
      // The relay was quicker, or another page: it is over, and that was all that was wanted.
      if (problemOf(error).code !== 'not_found') throw error;
    }
  };

  return {
    told: (id) => void sureAt.set(id, seen(deck.session(id)?.box) + LOOKS),
    close: (id, name, run = () => end(id)) => {
      const session = deck.session(id);
      const idle = session?.runs === null && seen(session.box) >= (sureAt.get(id) ?? 0);
      const theirs = session?.external === true;
      // Gone already, or at its prompt: nothing is lost.
      if (session === undefined || session.state === 'ended' || (idle && !theirs)) {
        run()?.catch(toast.fail);
        return;
      }
      // The one that is there now: until the answer another one may have its name.
      const { startedAt } = session;
      const meansIt = () => {
        if (theirs) meant.set(id, startedAt);
        return run();
      };
      setAsks({ name, theirs, run: meansIt });
    },
    end,
    asks,
    answered: () => setAsks(undefined),
  };
};

export const CloserContext = createContext<Closer>();

export const useCloser = (): Closer => useContext(CloserContext);
