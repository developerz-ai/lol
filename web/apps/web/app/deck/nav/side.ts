// How the two sidebars are, kept in this browser: how wide, whether they are there, and what in them
// is folded: servers one does not look into, parts that say nothing new.
import { createContext, createSignal, useContext } from 'solid-js';
import type { DeckId } from '../store/types';

/** In rem, so that a reader's larger text widens them as well. */
export const LEFT = { least: 12.5, most: 30 } as const;
export const RIGHT = { least: 11, most: 30, made: 15 } as const;

export interface Wide {
  /** In rem; unset: as it was made. */
  width(): number | undefined;
  /** `done`: the hand let go, and it stays so. Unset: back to how it was made. */
  resize(rem: number | undefined, done: boolean): void;
}

export interface Side extends Wide {
  /** Only a rail of icons. */
  narrow(): boolean;
  toggle(): void;
  isShut(box: DeckId): boolean;
  /** Folds a server's tasks away, or shows them again. */
  shut(box: DeckId, on: boolean): void;
  /** The other one: what changed in the repository, and how a task goes. */
  readonly right: Wide & {
    isHidden(): boolean;
    toggle(): void;
    isFolded(part: string): boolean;
    fold(part: string, on: boolean): void;
  };
}

const KEY = 'lol.side';
/** Servers come and go, and nobody says here when one is gone. */
const MOST = 200;

interface Kept {
  readonly narrow: boolean;
  readonly shut: readonly DeckId[];
  readonly left: number | undefined;
  readonly isHidden: boolean;
  readonly folded: readonly string[];
  readonly right: number | undefined;
}

type Rems = { readonly least: number; readonly most: number };

const wide = (kept: unknown, { least, most }: Rems): number | undefined =>
  typeof kept === 'number' ? Math.min(most, Math.max(least, kept)) : undefined;

const texts = (kept: unknown): readonly string[] =>
  Array.isArray(kept) ? kept.filter((each) => typeof each === 'string') : [];

const read = (store: () => Pick<Storage, 'getItem'>): Kept => {
  let kept: Partial<Record<keyof Kept, unknown>> = {};
  try {
    kept = JSON.parse(store().getItem(KEY) ?? '{}') ?? {};
  } catch {
    // Switched off or cut short: all of it is open.
  }
  return {
    narrow: kept.narrow === true,
    shut: texts(kept.shut),
    left: wide(kept.left, LEFT),
    isHidden: kept.isHidden === true,
    folded: texts(kept.folded),
    right: wide(kept.right, RIGHT),
  };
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
  /** Told apart from the rest: while a hand drags, nothing else is to be drawn. */
  const widthOf = (which: 'left' | 'right'): Wide => {
    const [width, setWidth] = createSignal(now[which]);
    return {
      width,
      resize: (rem, done) => {
        setWidth(rem);
        if (done) keep({ [which]: rem });
      },
    };
  };
  const listed = (all: readonly string[], one: string, on: boolean): readonly string[] => {
    const others = all.filter((each) => each !== one);
    return on ? [...others, one].slice(-MOST) : others;
  };
  return {
    ...widthOf('left'),
    narrow: () => kept().narrow,
    toggle: () => keep({ narrow: !now.narrow }),
    isShut: (box) => kept().shut.includes(box),
    shut: (box, on) => keep({ shut: listed(now.shut, box, on) }),
    right: {
      ...widthOf('right'),
      isHidden: () => kept().isHidden,
      toggle: () => keep({ isHidden: !now.isHidden }),
      isFolded: (part) => kept().folded.includes(part),
      fold: (part, on) => keep({ folded: listed(now.folded, part, on) }),
    },
  };
};

export const SideContext = createContext<Side>();

export const useSide = (): Side => useContext(SideContext);
