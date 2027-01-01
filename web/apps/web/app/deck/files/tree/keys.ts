// What a key does in the tree, as the tree pattern of WAI-ARIA has it: the arrows walk and unfold,
// a letter goes to the next name that begins with it. F2, Delete and Ctrl+C as in every editor.
import { type Item, isItem, type TreeRow } from './rows';

export interface Press {
  readonly key: string;
  readonly altKey: boolean;
  readonly ctrlKey: boolean;
  readonly metaKey: boolean;
  readonly shiftKey: boolean;
}

export type Does =
  | { readonly does: 'go'; readonly to: Item }
  | { readonly does: 'unfold' | 'fold' | 'show' | 'rename' | 'delete' | 'copy'; readonly on: Item };

const PAGE = 10;

/** The folder this row is in, as a row of its own. */
export const folderOf = (rows: readonly TreeRow[], on: Item): Item | undefined => {
  const at = rows.indexOf(on);
  return rows
    .slice(0, Math.max(0, at))
    .findLast((each): each is Item => each.kind === 'dir' && each.level < on.level);
};

const walked = (rows: readonly TreeRow[], on: Item, key: string): Item | undefined => {
  const items = rows.filter(isItem);
  const at = items.indexOf(on);
  const to = {
    ArrowDown: at + 1,
    ArrowUp: at - 1,
    PageDown: Math.min(items.length - 1, at + PAGE),
    PageUp: Math.max(0, at - PAGE),
    Home: 0,
    End: items.length - 1,
  }[key];
  return to === undefined || to === at ? undefined : items[to];
};

/** `undefined`: it is none of the tree's, or there is nowhere to go. */
export const treeKey = (
  rows: readonly TreeRow[],
  on: Item,
  press: Press,
  /** What says "delete" on the keyboard of a Mac is `Backspace` to a page. */
  isMac = false,
): Does | undefined => {
  const { altKey, ctrlKey, metaKey, shiftKey } = press;
  const key = isMac && press.key === 'Backspace' ? 'Delete' : press.key;
  if (altKey || shiftKey) return undefined;
  if (ctrlKey || metaKey) return key.toLowerCase() === 'c' ? { does: 'copy', on } : undefined;
  const isDir = on.kind === 'dir';
  switch (key) {
    case 'Enter':
    case ' ':
      return { does: isDir ? (on.isOpen ? 'fold' : 'unfold') : 'show', on };
    case 'F2':
      return { does: 'rename', on };
    case 'Delete':
      return { does: 'delete', on };
    case 'ArrowRight': {
      if (!isDir) return undefined;
      if (!on.isOpen) return { does: 'unfold', on };
      const next = rows[rows.indexOf(on) + 1];
      return isItem(next) && next.level > on.level ? { does: 'go', to: next } : undefined;
    }
    case 'ArrowLeft': {
      if (isDir && on.isOpen) return { does: 'fold', on };
      const to = folderOf(rows, on);
      return to === undefined ? undefined : { does: 'go', to };
    }
    default: {
      const to = walked(rows, on, key);
      return to === undefined ? undefined : { does: 'go', to };
    }
  }
};

/** So long after a letter the next one belongs to the same name. */
const WORD_MS = 700;

/** The names somebody types to go there. One and the same letter again goes on to the next. */
export const createTyping = () => {
  let typed = '';
  let typedAt = Number.NEGATIVE_INFINITY;
  return (
    rows: readonly TreeRow[],
    on: Item,
    { key, altKey, ctrlKey, metaKey }: Press,
    now: number,
  ): Item | undefined => {
    if (now - typedAt > WORD_MS) typed = '';
    // A blank begins no name: alone it is a press on the row.
    if ([...key].length !== 1 || altKey || ctrlKey || metaKey || (key === ' ' && typed === '')) {
      return undefined;
    }
    typed += key.toLowerCase();
    typedAt = now;
    const items = rows.filter(isItem);
    const isOne = [...typed].every((letter) => letter === typed[0]);
    const word = isOne ? (typed[0] ?? '') : typed;
    const from = items.indexOf(on) + (isOne ? 1 : 0);
    return [...items.slice(from), ...items.slice(0, from)].find(({ name }) =>
      name.toLowerCase().startsWith(word),
    );
  };
};
