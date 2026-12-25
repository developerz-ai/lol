// The terminal's colours, out of the page's own tokens: a program's red is the page's red, and
// light and dark follow the page. No colour is written here.
import type { ITheme } from '@xterm/xterm';

type Rgb = readonly [number, number, number];

/** Reads one colour token as it is on the page now: `38 34 31`. */
export type ReadToken = (name: string) => string;

const channels = (text: string): Rgb => {
  const [r = 0, g = 0, b = 0] = text
    .trim()
    .split(/[\s,]+/)
    .map(Number);
  return [r, g, b];
};

const css = ([r, g, b]: Rgb, alpha = 1): string =>
  `rgba(${Math.round(r)}, ${Math.round(g)}, ${Math.round(b)}, ${alpha})`;

const mix = (a: Rgb, b: Rgb, share: number): Rgb => [
  a[0] + (b[0] - a[0]) * share,
  a[1] + (b[1] - a[1]) * share,
  a[2] + (b[2] - a[2]) * share,
];

const light = ([r, g, b]: Rgb): number => 0.2126 * r + 0.7152 * g + 0.0722 * b;

/** Contrast xterm makes sure of for text, whatever a program picked: WCAG AA. */
export const CONTRAST = 4.5;

export const themeOf = (read: ReadToken): ITheme => {
  const token = (name: string): Rgb => channels(read(name));
  const bg = token('bg');
  const fg = token('fg');
  const strong = token('fg-strong');
  const muted = token('fg-muted');
  const accent = token('accent');
  const red = token('danger');
  const green = token('success');
  const yellow = token('warning');
  const blue = token('info');
  const magenta = token('chart-5');
  const cyan = mix(green, blue, 0.5);
  const bright = (colour: Rgb): string => css(mix(colour, strong, 0.25));
  const dark = light(bg) < light(fg);
  return {
    background: css(bg),
    foreground: css(fg),
    cursor: css(accent),
    cursorAccent: css(bg),
    selectionBackground: css(accent, 0.35),
    selectionInactiveBackground: css(accent, 0.2),
    scrollbarSliderBackground: css(muted, 0.3),
    scrollbarSliderHoverBackground: css(muted, 0.5),
    scrollbarSliderActiveBackground: css(muted, 0.6),
    // "Black" and "white" are backgrounds as often as text: the ends of the page's own scale.
    black: css(dark ? token('surface') : fg),
    brightBlack: css(muted),
    white: css(dark ? fg : token('line')),
    brightWhite: css(dark ? strong : token('surface-raised')),
    red: css(red),
    green: css(green),
    yellow: css(yellow),
    blue: css(blue),
    magenta: css(magenta),
    cyan: css(cyan),
    brightRed: bright(red),
    brightGreen: bright(green),
    brightYellow: bright(yellow),
    brightBlue: bright(blue),
    brightMagenta: bright(magenta),
    brightCyan: bright(cyan),
  };
};
