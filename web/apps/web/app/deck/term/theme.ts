// The terminal's colours, out of the page's own tokens: a program's red is the page's red. No
// colour is written here.
import type { ITheme } from '@xterm/xterm';

type Rgb = readonly [number, number, number];

/** Reads one colour token of the page: `38 34 31`. */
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

/** Contrast xterm makes sure of for text, whatever a program picked: WCAG AA. */
export const CONTRAST = 4.5;

export const themeOf = (read: ReadToken): ITheme => {
  const token = (name: string): Rgb => channels(read(name));
  const bg = token('bg');
  const fg = token('fg');
  const strong = token('fg-strong');
  const muted = token('fg-muted');
  const red = token('danger');
  const green = token('success');
  const yellow = token('warning');
  const blue = token('info');
  const magenta = token('chart-5');
  const cyan = mix(green, blue, 0.5);
  const bright = (colour: Rgb): string => css(mix(colour, strong, 0.25));
  return {
    background: css(bg),
    foreground: css(fg),
    cursor: css(token('accent')),
    cursorAccent: css(bg),
    // The blue of everything that is selected on the page; paler while the keys are elsewhere.
    selectionBackground: css(token('chart-1'), 0.3),
    selectionInactiveBackground: css(token('chart-1'), 0.18),
    scrollbarSliderBackground: css(muted, 0.25),
    scrollbarSliderHoverBackground: css(muted, 0.45),
    scrollbarSliderActiveBackground: css(muted, 0.6),
    // "Black" and "white" are backgrounds as often as text: the ends of the page's own scale. Black
    // is a step above the ground, or a bar that a program draws in it would not be seen.
    black: css(token('surface')),
    brightBlack: css(muted),
    white: css(fg),
    brightWhite: css(strong),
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
