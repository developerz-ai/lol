// How wide the side of the files window is and whether it is there: the same for every window in
// this browser, as somebody has it who works here every day.
import { createSignal } from 'solid-js';

/** In rem, so that a reader's larger text widens it as well. */
export const LEAST = 14;
export const MOST = 40;
export const USUAL = 20;

const KEY = 'lol.files.side';

interface Kept {
  readonly width: number;
  readonly isHidden: boolean;
}

const read = (store: () => Pick<Storage, 'getItem'>): Kept => {
  try {
    const kept = JSON.parse(store().getItem(KEY) ?? '{}') as Partial<Record<keyof Kept, unknown>>;
    const width = Number.isFinite(kept.width) ? Number(kept.width) : USUAL;
    return { width: Math.min(MOST, Math.max(LEAST, width)), isHidden: kept.isHidden === true };
  } catch {
    // Switched off or cut short: as it was made.
    return { width: USUAL, isHidden: false };
  }
};

export const createFilesSide = (store: () => Pick<Storage, 'getItem' | 'setItem'>) => {
  // Beside the signal, which a second change in the same moment would still read as it was.
  let now = read(store);
  const [kept, setKept] = createSignal(now);
  const change = (next: Partial<Kept>, isToKeep: boolean): void => {
    now = { ...now, ...next };
    setKept(now);
    if (!isToKeep) return;
    try {
      store().setItem(KEY, JSON.stringify(now));
    } catch {
      // Full or switched off: it is as it was at the next visit.
    }
  };
  return {
    width: (): number => kept().width,
    isHidden: (): boolean => kept().isHidden,
    /** `isDone`: the hand let go. */
    widen: (width: number, isDone: boolean): void => change({ width }, isDone),
    hide: (isHidden: boolean): void => change({ isHidden }, true),
    toggle: (): void => change({ isHidden: !now.isHidden }, true),
  };
};

export type FilesSideKept = ReturnType<typeof createFilesSide>;
