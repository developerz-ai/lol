// Keys by the names that are printed on them.

/** Apple keyboards have a command key; everybody else holds control. */
export const isApple = (platform: string): boolean => /mac|iphone|ipad/i.test(platform);

const APPLE: Readonly<Record<string, string>> = { mod: '⌘', alt: '⌥', shift: '⇧', enter: '↵' };
const OTHER: Readonly<Record<string, string>> = {
  mod: 'Ctrl',
  alt: 'Alt',
  shift: 'Shift',
  enter: 'Enter',
};

export const keyNames = (combo: string, apple: boolean): string =>
  combo
    .split('+')
    .map((key) => (apple ? APPLE : OTHER)[key] ?? key.toUpperCase())
    .join(apple ? '' : ' ');
