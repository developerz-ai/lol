// Keys by the names that are printed on them.

/** Apple keyboards have a command key; everybody else holds control. */
export const isApple = (platform: string): boolean => /mac|iphone|ipad/i.test(platform);

const ARROWS = {
  left: '←',
  right: '→',
  up: '↑',
  down: '↓',
  arrows: '← ↑ → ↓',
  plus: '+',
  minus: '−',
  home: 'Home',
  end: 'End',
};
const APPLE: Readonly<Record<string, string>> = {
  ...ARROWS,
  mod: '⌘',
  alt: '⌥',
  shift: '⇧',
  enter: '↵',
  escape: 'Esc',
  delete: '⌫',
};
const OTHER: Readonly<Record<string, string>> = {
  ...ARROWS,
  mod: 'Ctrl',
  alt: 'Alt',
  shift: 'Shift',
  enter: 'Enter',
  escape: 'Esc',
  delete: 'Del',
};

/** As a Mac writes them in its own menus; on other keyboards it is `Ctrl` first. */
const HELD_ON_APPLE = ['alt', 'shift', 'mod'];
const rank = (key: string): number => {
  const at = HELD_ON_APPLE.indexOf(key);
  return at < 0 ? HELD_ON_APPLE.length : at;
};

export const keyNames = (combo: string, apple: boolean): string => {
  const keys = combo.split('+');
  return (apple ? keys.toSorted((a, b) => rank(a) - rank(b)) : keys)
    .map((key) => (apple ? APPLE : OTHER)[key] ?? key.toUpperCase())
    .join(apple ? '' : ' ');
};
