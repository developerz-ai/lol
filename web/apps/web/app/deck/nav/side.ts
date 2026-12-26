// What of the sidebar is folded, kept in this browser: servers one does not look into, and the
// whole of it where a terminal needs the width.
import { createContext, createSignal, useContext } from 'solid-js';
import type { DeckId } from '../store/types';

export interface Side {
  /** Only a rail of icons. */
  narrow(): boolean;
  toggle(): void;
  isShut(box: DeckId): boolean;
  /** Folds a server's tasks away, or shows them again. */
  shut(box: DeckId, on: boolean): void;
}

const KEY = 'lol.side';
/** Servers come and go, and nobody says here when one is gone. */
const MOST = 200;

interface Kept {
  readonly narrow: boolean;
  readonly shut: readonly DeckId[];
}

const read = (store: () => Pick<Storage, 'getItem'>): Kept => {
  try {
    const kept = JSON.parse(store().getItem(KEY) ?? '{}') as Partial<Record<keyof Kept, unknown>>;
    const shut = Array.isArray(kept.shut) ? kept.shut : [];
    return { narrow: kept.narrow === true, shut: shut.filter((id) => typeof id === 'string') };
  } catch {
    // Switched off or cut short: all of it is open.
    return { narrow: false, shut: [] };
  }
};

export const createSide = (store: () => Pick<Storage, 'getItem' | 'setItem'>): Side => {
  // Beside the signal, which a second change in the same moment would still read as it was.
  let now = read(store);
  const [kept, setKept] = createSignal<Kept>(now);
  const keep = (change: Partial<Kept>): void => {
    now = { ...now, ...change };
    setKept(now);
    try {
      store().setItem(KEY, JSON.stringify(now));
    } catch {
      // Full or switched off: it is as it was at the next visit.
    }
  };
  return {
    narrow: () => kept().narrow,
    toggle: () => keep({ narrow: !now.narrow }),
    isShut: (box) => kept().shut.includes(box),
    shut: (box, on) => {
      const others = now.shut.filter((id) => id !== box);
      keep({ shut: on ? [...others, box].slice(-MOST) : others });
    },
  };
};

export const SideContext = createContext<Side>();

export const useSide = (): Side => useContext(SideContext);
