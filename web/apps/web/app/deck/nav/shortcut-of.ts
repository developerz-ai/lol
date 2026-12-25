// What a key press means. `mod+k` and `alt+1…9` go somewhere wherever one types; single letters
// only where nobody does.

export type Shortcut =
  | { readonly does: 'switch' | 'new' | 'keys' | 'home' }
  | { readonly does: 'session'; readonly at: number };

export interface KeyPress {
  readonly key: string;
  readonly code: string;
  readonly altKey: boolean;
  readonly ctrlKey: boolean;
  readonly metaKey: boolean;
}

/** `typing`: the focus is where letters are text. */
export const shortcutOf = (press: KeyPress, typing: boolean): Shortcut | undefined => {
  const mod = press.ctrlKey || press.metaKey;
  if (mod && !press.altKey && press.key.toLowerCase() === 'k') return { does: 'switch' };
  // By place: with alt held a Mac types another letter.
  const digit = /^Digit([1-9])$/.exec(press.code)?.[1];
  if (press.altKey && !mod && digit !== undefined)
    return { does: 'session', at: Number(digit) - 1 };
  if (typing || mod || press.altKey) return undefined;
  if (press.key === '?') return { does: 'keys' };
  if (press.key === 'n') return { does: 'new' };
  return press.key === 'h' ? { does: 'home' } : undefined;
};
