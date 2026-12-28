// The names of all files under a folder, for the field that finds one. They can be megabytes, so
// they are read when somebody looks for one, once a window; those of the last time are there until then.
import { MOST_NAMES, type Problem } from '@web/protocol';
import { type Accessor, createMemo, createSignal, untrack } from 'solid-js';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';
import { indexOf } from './match';
import { nameLists } from './places';

export const createNames = (deck: Pick<Deck, 'call'>, box: DeckId, dir: Accessor<string>) => {
  /** Rises with each list that came. */
  const [came, setCame] = createSignal(0);
  const [whys, setWhys] = createSignal<ReadonlyMap<string, Problem>>(new Map());
  const asked = new Set<string>();
  const list = createMemo(() => {
    came();
    return nameLists.of(box, dir());
  });
  const read = (): void => {
    const from = untrack(dir);
    if (asked.has(from)) return;
    asked.add(from);
    deck.call(box, 'files.names', { box, dir: from }).then(
      ({ names, more }) => {
        nameLists.keep(box, from, { names: names.slice(0, MOST_NAMES), more });
        setCame((count) => count + 1);
      },
      (error) => {
        asked.delete(from); // the next one who looks asks again
        setWhys((was) => new Map(was).set(from, problemOf(error)));
      },
    );
  };
  return {
    read,
    /** `undefined`: nobody knows them yet. */
    index: createMemo(() => {
      const known = list();
      return known === undefined ? undefined : indexOf(known.names);
    }),
    isMore: (): boolean => list()?.more === true,
    why: (): Problem | undefined => (list() === undefined ? whys().get(dir()) : undefined),
  };
};

export type Names = ReturnType<typeof createNames>;
