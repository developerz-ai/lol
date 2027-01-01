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
};
const APPLE: Readonly<Record<string, string>> = {
  ...ARROWS,
  mod: '⌘',
  alt: '⌥',
  shift: '⇧',
  enter: '↵',
  delete: '⌫',
};
const OTHER: Readonly<Record<string, string>> = {
  ...ARROWS,
  mod: 'Ctrl',
  alt: 'Alt',
  shift: 'Shift',
  enter: 'Enter',
  delete: 'Del',
};

export const keyNames = (combo: string, apple: boolean): string =>
  combo
    .split('+')
    .map((key) => (apple ? APPLE : OTHER)[key] ?? key.toUpperCase())
    .join(apple ? '' : ' ');
