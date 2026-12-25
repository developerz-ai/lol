// The keys a phone's keyboard has not, as the bytes a terminal sends for them.

export type BarKey = 'esc' | 'tab' | 'up' | 'down' | 'left' | 'right';

/** Ctrl on the key bar: for the next key, or until tapped again. */
export type Sticky = 'off' | 'once' | 'locked';

const ESC = '\x1b';
const ARROWS = { up: 'A', down: 'B', right: 'C', left: 'D' } as const;

/** One tap holds Ctrl for one key, a second one locks it, a third lets go. */
export const nextSticky = (now: Sticky): Sticky =>
  now === 'off' ? 'once' : now === 'once' ? 'locked' : 'off';

export const spent = (now: Sticky): Sticky => (now === 'once' ? 'off' : now);

/** `application`: the program asked for the other form of the arrows (vim, less). */
export const barKey = (key: BarKey, ctrl: boolean, application: boolean): string => {
  if (key === 'esc') return ESC;
  if (key === 'tab') return ctrl ? `${ESC}[Z` : '\t';
  if (ctrl) return `${ESC}[1;5${ARROWS[key]}`;
  return `${ESC}${application ? 'O' : '['}${ARROWS[key]}`;
};

/** What Ctrl makes of a typed character; one it has no meaning for stays as it is. */
export const withCtrl = (text: string): string => {
  if (text.length !== 1) return text;
  if (text === ' ' || text === '2') return '\0';
  if (text === '?' || text === '8') return '\x7f';
  if (text === '/') return '\x1f';
  const code = text.toUpperCase().charCodeAt(0);
  return code >= 0x40 && code <= 0x5f ? String.fromCharCode(code & 0x1f) : text;
};
