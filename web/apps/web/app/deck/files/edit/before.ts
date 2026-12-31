// What the last commit has of a file that is open: the changes are what differs from it.
import type { ChangedFile, Problem } from '@web/protocol';
import { createEffect, createMemo, createSignal, untrack } from 'solid-js';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import { readText } from '../line-ends';

export interface Before {
  /** `null`: the last commit has no such file. `undefined`: nobody knows it, or not yet. */
  readonly text: () => string | null | undefined;
  /** Why it is not known. */
  readonly why: () => Problem | undefined;
  /** It never will be: the relay is older than the page, or the file is no text there. */
  readonly isNever: () => boolean;
  readonly ask: () => void;
}

const NEVER: ReadonlySet<string> = new Set(['invalid', 'not_text', 'too_big']);

export const createBefore = (
  deck: Pick<Deck, 'call'>,
  file: {
    readonly box: DeckId;
    readonly path: string;
    /** What git says of it, and the root of its repository. */
    readonly change: () => ChangedFile | undefined;
    readonly root: () => string | undefined;
    /** The last one of that. */
    readonly commit: () => string | undefined;
    /** Somebody types in it, so it is about to be changed. */
    readonly isEdited: () => boolean;
  },
): Before => {
  const { box, path } = file;
  const [text, setText] = createSignal<string | null | undefined>();
  const [why, setWhy] = createSignal<Problem | undefined>();
  /** Where it was then; `null` when there was none. `undefined`: nobody has to know. */
  const place = (): string | null | undefined => {
    const [change, root] = [file.change(), file.root()];
    if (change?.was !== undefined && root !== undefined) return `${root}/${change.was}`;
    if (change?.state === 'new') return null;
    return change !== undefined || (root !== undefined && file.isEdited()) ? path : undefined;
  };
  let turn = 0;
  const ask = async (at: string | null | undefined): Promise<void> => {
    turn += 1;
    const mine = turn;
    if (at === undefined || at === null) {
      setText(at);
      setWhy(undefined);
      return;
    }
    try {
      const got = await deck.call(box, 'files.before', { box, path: at });
      if (mine !== turn) return;
      // As a field has it, and the text beside it: how its lines end is no change.
      setText(got.text === null ? null : readText(got.text).text);
      setWhy(undefined);
    } catch (error) {
      if (mine !== turn) return;
      setText(undefined);
      setWhy(problemOf(error));
    }
  };
  // Whatever git says anew may be a commit: then this is another text. An agent that writes and commits
  // between two questions leaves no other sign.
  const said = createMemo(() =>
    JSON.stringify([place(), file.root(), file.commit(), file.change()]),
  );
  createEffect(
    () => ({ said: said(), at: untrack(place) }),
    ({ at }) => void ask(at),
  );
  return {
    ...{ text, why },
    isNever: () => NEVER.has(why()?.code ?? ''),
    ask: () => void ask(place()),
  };
};
