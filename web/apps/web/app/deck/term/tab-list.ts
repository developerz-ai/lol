// Which tabs a session's page has, and what the shells among them are called.
import type { DeckId } from '../store/types';

/** `agent`: lol as a page. `term`: the same lol as a terminal. Else a shell beside it. */
export type TabId = 'agent' | 'term' | DeckId;

/**
 * Numbers for shells, given in the order they are first seen and kept: closing the first does not
 * rename the second under somebody's hand.
 */
export const shellNumbers = (): ((shells: readonly DeckId[]) => readonly number[]) => {
  const numbers = new Map<DeckId, number>();
  return (shells) =>
    shells.map((id) => {
      const known = numbers.get(id);
      if (known !== undefined) return known;
      const taken = new Set(shells.map((each) => numbers.get(each)));
      let next = 1;
      while (taken.has(next)) next += 1;
      numbers.set(id, next);
      return next;
    });
};

/** The tab the link names, if there is such a one. */
export const tabOf = (
  asked: TabId | undefined,
  shells: readonly DeckId[],
  agent: boolean,
): TabId => {
  if (!agent) return 'term';
  if (asked === undefined || asked === 'agent') return 'agent';
  return asked === 'term' || shells.includes(asked) ? asked : 'agent';
};

/** Where one is after `closed` went: the shell before it, else lol's own terminal. */
export const afterClosing = (closed: DeckId, shells: readonly DeckId[]): TabId => {
  const at = shells.indexOf(closed);
  return shells[at - 1] ?? shells[at + 1] ?? 'term';
};
