// The tabs of a page and the panes in them, as plain data: what somebody split, put together with
// what there is by now. A relay knows nothing of it, so it is kept in the browser.
import type { DeckId } from '../store/types';
import { heirOf, only, type Pane, panesOf, readTree, type Tree } from './split';

/** `agent`: lol as a page. `term`: the same lol as a terminal. Else a shell. */
export type PaneId = 'agent' | 'term' | DeckId;

export type Desk = readonly Tree[];

const firstOf = (tree: Tree): Pane => (typeof tree === 'string' ? tree : firstOf(tree.first));

/**
 * The tabs for the panes that are there: the ones that were split as they were, without what is
 * gone, and each other pane in a tab of its own. They stand in the order of their first panes.
 */
export const settled = (kept: Desk, there: readonly Pane[]): Desk => {
  const place = new Map(there.map((pane, at) => [pane, at]));
  const tabs = kept
    .map((tree) => only(tree, (pane) => place.has(pane)))
    .filter((tree) => tree !== undefined);
  const held = new Set(tabs.flatMap(panesOf));
  const alone = there.filter((pane) => !held.has(pane));
  const at = (tree: Tree): number => place.get(firstOf(tree)) ?? 0;
  return [...tabs, ...alone].toSorted((a, b) => at(a) - at(b));
};

export const tabOf = (desk: Desk, pane: Pane): Tree | undefined =>
  desk.find((tree) => panesOf(tree).includes(pane));

/**
 * What is in front when `gone` is not there any more: its neighbour in `kept`, where it still
 * stands, else what was in front before it, else the first there is.
 */
export const nextTo = (
  kept: Desk,
  gone: Pane,
  there: ReadonlySet<Pane>,
  /** What was in front, the latest last. */
  before: readonly Pane[],
): Pane | undefined => {
  const tab = tabOf(kept, gone);
  const left = tab && only(tab, (pane) => pane === gone || there.has(pane));
  const heir = left === undefined ? undefined : heirOf(left, gone);
  return heir ?? before.findLast((pane) => there.has(pane)) ?? [...there][0];
};

const KEY = 'lol.desks';
/** Tasks come and go, and nobody says here when one is over. */
const MOST = 50;

type Kept = readonly (readonly [of: string, tabs: readonly unknown[]])[];

const readAll = (store: () => Pick<Storage, 'getItem'>): Kept => {
  try {
    const kept: unknown = JSON.parse(store().getItem(KEY) ?? '[]');
    return Array.isArray(kept)
      ? kept.filter((each) => typeof each?.[0] === 'string' && Array.isArray(each[1]))
      : [];
  } catch {
    // Switched off or cut short: nothing is split then.
    return [];
  }
};

/** What was split on the page of that task or server. */
export const readDesk = (store: () => Pick<Storage, 'getItem'>, of: DeckId): Desk => {
  const tabs = readAll(store).find(([key]) => key === of)?.[1] ?? [];
  const seen = new Set<Pane>();
  return tabs.map((tab) => readTree(tab, seen)).filter((tree) => tree !== undefined);
};

export const keepDesk = (
  store: () => Pick<Storage, 'getItem' | 'setItem'>,
  of: DeckId,
  desk: Desk,
): void => {
  const others = readAll(store).filter(([key]) => key !== of);
  const tabs = desk.filter((tree) => typeof tree !== 'string');
  const all: Kept = tabs.length === 0 ? others : [...others, [of, tabs]];
  try {
    store().setItem(KEY, JSON.stringify(all.slice(-MOST)));
  } catch {
    // Full or switched off: it stays split until the page is loaded again.
  }
};

/**
 * Names for terminals. The second one with a name gets a number, and keeps it: closing the first
 * does not rename the second under somebody's hand.
 */
export const namer = (): ((
  panes: readonly { readonly id: Pane; readonly base: string }[],
) => readonly string[]) => {
  const known = new Map<Pane, { readonly base: string; readonly number: number }>();
  return (panes) => {
    const taken = new Map<string, Set<number>>();
    const numbersOf = (base: string): Set<number> => {
      const numbers = taken.get(base) ?? new Set();
      taken.set(base, numbers);
      return numbers;
    };
    for (const { id, base } of panes) {
      const before = known.get(id);
      if (before?.base === base) numbersOf(base).add(before.number);
      else known.delete(id);
    }
    return panes.map(({ id, base }) => {
      const numbers = numbersOf(base);
      let number = known.get(id)?.number;
      if (number === undefined) {
        number = 1;
        while (numbers.has(number)) number += 1;
        numbers.add(number);
        known.set(id, { base, number });
      }
      return number === 1 ? base : `${base} ${number}`;
    });
  };
};
