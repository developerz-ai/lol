// What a key press means. `mod+k`, `alt+1…9` and whatever is held with Alt and Shift go wherever
// one types, a terminal included; single letters only where nobody does.
import type { Side, Way } from '../term/split';

export type Shortcut =
  | { readonly does: 'switch' | 'new' | 'terminal' | 'keys' | 'home' | 'side' }
  | { readonly does: 'session'; readonly at: number }
  | PaneShortcut;

/** For the page that has panes, if there is one. */
export type PaneShortcut =
  | { readonly does: 'split'; readonly way: Way }
  | { readonly does: 'move'; readonly to: Side }
  | { readonly does: 'grow'; readonly by: 1 | -1 }
  | { readonly does: 'files' }
  /** One of them by its name. */
  | { readonly does: 'file' }
  /** The sidebar on the right. */
  | { readonly does: 'about' }
  | { readonly does: 'close' };

export interface KeyPress {
  readonly key: string;
  readonly code: string;
  readonly altKey: boolean;
  readonly ctrlKey: boolean;
  readonly metaKey: boolean;
  readonly shiftKey: boolean;
}

const HELD: Readonly<Record<string, Shortcut>> = {
  t: { does: 'terminal' },
  n: { does: 'new' },
  b: { does: 'side' },
  r: { does: 'split', way: 'row' },
  d: { does: 'split', way: 'column' },
  f: { does: 'files' },
  o: { does: 'file' },
  g: { does: 'about' },
  x: { does: 'close' },
  arrowleft: { does: 'move', to: 'left' },
  arrowright: { does: 'move', to: 'right' },
  arrowup: { does: 'move', to: 'up' },
  arrowdown: { does: 'move', to: 'down' },
  '+': { does: 'grow', by: 1 },
  '=': { does: 'grow', by: 1 },
  '-': { does: 'grow', by: -1 },
  _: { does: 'grow', by: -1 },
};

const PLAIN: Readonly<Record<string, Shortcut>> = {
  '?': { does: 'keys' },
  h: { does: 'home' },
  n: { does: 'new' },
  t: { does: 'terminal' },
};

const CODES: Readonly<Record<string, string>> = { Equal: '+', Minus: '-' };

const own = (table: Readonly<Record<string, Shortcut>>, key: string): Shortcut | undefined =>
  Object.hasOwn(table, key) ? table[key] : undefined;

/** `typing`: the focus is where letters are text. */
export const shortcutOf = (press: KeyPress, typing: boolean): Shortcut | undefined => {
  const mod = press.ctrlKey || press.metaKey;
  const key = press.key.toLowerCase();
  if (mod) return !press.altKey && key === 'k' ? { does: 'switch' } : undefined;
  if (!press.altKey) return typing ? undefined : own(PLAIN, key);
  // By place: with alt held a Mac types another letter.
  const digit = /^Digit([1-9])$/.exec(press.code)?.[1];
  if (digit !== undefined) return { does: 'session', at: Number(digit) - 1 };
  if (!press.shiftKey) return undefined;
  const place = /^Key([A-Z])$/.exec(press.code)?.[1]?.toLowerCase() ?? CODES[press.code];
  return own(HELD, key) ?? (place === undefined ? undefined : own(HELD, place));
};
