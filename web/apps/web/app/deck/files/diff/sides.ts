// Whether changes are looked at side by side, on this device: in one column until somebody says so.

const KEY = 'lol.diff.sides';

export const isSideBySide = (store: () => Pick<Storage, 'getItem'>): boolean => {
  try {
    return store().getItem(KEY) === 'yes';
  } catch {
    return false; // switched off
  }
};

export const keepSideBySide = (store: () => Pick<Storage, 'setItem'>, isWanted: boolean): void => {
  try {
    store().setItem(KEY, isWanted ? 'yes' : 'no');
  } catch {
    // Full or switched off: it holds until the page is closed.
  }
};
