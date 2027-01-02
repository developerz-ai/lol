// The keys of the files window beside those of the deck: what every editor has them for. By their
// place where Alt is held, as a Mac types another letter then.
import type { KeyPress } from '../nav/shortcut-of';

export type WindowKey =
  ('file' | 'side' | 'search' | 'tree' | 'changes') | ('new' | 'keys' | 'close' | 'save' | 'all');

/** `isTyping`: in a field, where a key that writes something writes it. */
export const windowKey = (press: KeyPress, isTyping = false): WindowKey | undefined => {
  const { altKey, shiftKey } = press;
  const mod = press.ctrlKey || press.metaKey;
  const key = press.key.toLowerCase();
  if (altKey) {
    if (mod || shiftKey) return undefined;
    const letter = press.code === 'KeyW' ? 'w' : press.code === 'KeyN' ? 'n' : undefined;
    if (letter === undefined || (isTyping && key !== letter)) return undefined;
    return letter === 'w' ? 'close' : 'new';
  }
  if (!mod) return key === '?' && !isTyping ? 'keys' : undefined;
  if (shiftKey) return ({ f: 'search', e: 'tree', g: 'changes' } as const)[key];
  // All of the file that is read, and in a field all that is typed there.
  if (key === 'a') return isTyping ? undefined : 'all';
  return ({ p: 'file', b: 'side', s: 'save' } as const)[key];
};

/** Whether what is pressed there is typed into it. */
export const isField = (target: unknown): boolean =>
  /^(?:INPUT|TEXTAREA)$/.test((target as Partial<Element> | null)?.nodeName ?? '');

/** Longer than this it is no word that somebody looks for. */
const MOST_TEXT = 200;

/** What is marked, to be looked for: its first line. `undefined`: nothing is. */
export const markedText = (page: Document = document): string | undefined => {
  const { activeElement } = page;
  const field =
    activeElement?.nodeName === 'TEXTAREA' ? (activeElement as HTMLTextAreaElement) : null;
  const text =
    field === null
      ? String(page.getSelection?.() ?? '')
      : field.value.slice(field.selectionStart, field.selectionEnd);
  const line = text.trim().split('\n')[0]?.trim() ?? '';
  return line === '' ? undefined : line.slice(0, MOST_TEXT);
};
