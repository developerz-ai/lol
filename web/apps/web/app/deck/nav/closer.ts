// Closing a terminal, from its tab, its row in the sidebar or by a key: at once while it stands at
// its prompt, after a question while something runs in it or nobody can tell.
import { createContext, createEffect, createSignal, useContext } from 'solid-js';
import type { Toasts } from '../parts/toast';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';

export interface Closing {
  readonly name: string;
  /** Not started from here: an editor may hang on it. */
  readonly theirs: boolean;
  readonly run: () => void;
}

export interface Closer {
  /** A line went to it: something may run in it by now. */
  told(id: DeckId): void;
  /** `run`: what the page it is on does then, where there is one. */
  close(id: DeckId, name: string, run?: () => void): void;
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
  const looks = new Map<DeckId, { readonly at: number; readonly count: number }>();
  const sureAt = new Map<DeckId, number>();
  const seen = (box: DeckId | undefined): number => looks.get(box ?? '')?.count ?? 0;
  createEffect(
    () => deck.boxIds().map((box) => ({ box, at: deck.vitals(box)?.at ?? 0 })),
    (all) => {
      for (const { box, at } of all) {
        const before = looks.get(box);
        if (before?.at !== at) looks.set(box, { at, count: (before?.count ?? 0) + 1 });
      }
    },
  );

  const end = async (id: DeckId): Promise<void> => {
    try {
      await deck.call(id, 'session.close', { session: id });
    } catch (error) {
      // The relay was quicker, or another page: it is over, and that was all that was wanted.
      if (problemOf(error).code !== 'not_found') throw error;
    }
  };

  return {
    told: (id) => void sureAt.set(id, seen(deck.session(id)?.box) + LOOKS),
    close: (id, name, run = () => void end(id).catch(toast.fail)) => {
      const session = deck.session(id);
      const idle = session?.runs === null && seen(session.box) >= (sureAt.get(id) ?? 0);
      const theirs = session?.external === true;
      // Gone already, or at its prompt: nothing is lost.
      if (session === undefined || session.state === 'ended' || (idle && !theirs)) run();
      else setAsks({ name, theirs, run });
    },
    end,
    asks,
    answered: () => setAsks(undefined),
  };
};

export const CloserContext = createContext<Closer>();

export const useCloser = (): Closer => useContext(CloserContext);
