// The size of a terminal's letters somebody chose with two fingers, on this device.
import { FONT } from './fit';

const KEY = 'lol.term.font';

export const chosenFont = (storage: Pick<Storage, 'getItem'>): number | null => {
  const size = Number(storage.getItem(KEY));
  return Number.isInteger(size) && size >= FONT.min && size <= FONT.max ? size : null;
};

export const keepFont = (storage: Pick<Storage, 'setItem'>, size: number): void => {
  try {
    storage.setItem(KEY, String(size));
  } catch {
    // Private windows may keep nothing: it holds until the page is closed.
  }
};
