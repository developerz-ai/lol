// What stands side by side, for whoever shows it beside its page: the sidebar has the terminals of
// one tab as one group. The desks are kept in the browser (`desk.ts`), and nothing else knows them.
import { createContext, createSignal, useContext } from 'solid-js';
import type { DeckId } from '../store/types';
import { type Desk, settled } from './desk';
import { panesOf } from './split';

export type DeskStore = Pick<Storage, 'getItem' | 'setItem'>;

/** The browser's store, read again wherever it was read when a desk in it changes. */
export const hearsOfDesks = (store: () => DeskStore): DeskStore => {
  const [version, setVersion] = createSignal(0);
  return {
    getItem: (key) => {
      version();
      return store().getItem(key);
    },
    setItem: (key, value) => {
      store().setItem(key, value);
      setVersion((was) => was + 1);
    },
  };
};

export interface Row {
  readonly id: DeckId;
  /** Where it stands among those it shares a tab with; unset: it has one of its own. */
  readonly side?: 'first' | 'middle' | 'last';
}

const inGroups = (groups: readonly (readonly DeckId[])[]): readonly Row[] =>
  groups.flatMap((group) =>
    group.map((id, at): Row => {
      if (group.length === 1) return { id };
      if (at === 0) return { id, side: 'first' };
      return { id, side: at === group.length - 1 ? 'last' : 'middle' };
    }),
  );

/** A server's own terminals, in the order of its tabs. */
export const shellRows = (kept: Desk, shells: readonly DeckId[]): readonly Row[] =>
  inGroups(settled(kept, shells).map(panesOf));

/** A task with the terminals beside it: first those that share a tab with it. */
export const taskRows = (kept: Desk, task: DeckId, beside: readonly DeckId[]): readonly Row[] => {
  const own = new Set(['agent', 'term']);
  const tabs = settled(kept, [...own, ...beside]).map(panesOf);
  const withTask = tabs.filter((tab) => tab.some((pane) => own.has(pane)));
  const others = tabs.filter((tab) => !withTask.includes(tab));
  return inGroups([[task, ...withTask.flat().filter((pane) => !own.has(pane))], ...others]);
};

export const DesksContext = createContext<DeskStore>();

export const useDesks = (): DeskStore => useContext(DesksContext);
