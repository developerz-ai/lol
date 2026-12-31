// lol's look as the framework's roles: off-white ink on a near-black ground, grey rules, and no
// accent hue at all: what can be pressed is ink. All greys lean a little to blue, none is neutral
// or warm. There is one look, and it is dark. `defineTheme` measures its pairs against WCAG 2.2 AA
// when this loads, `theme.test.ts` those that only this app has.
// The one colour with a meaning of its own, the highlighter, is in `global.scss`. DESIGN.md says why.
import { colorTokens, defineTheme } from '@ultimat3/ui';

// Each system's own face by its name, `system-ui` last: a bare Linux answers that with DejaVu Sans.
const SANS =
  "Inter, -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, 'Noto Sans', Ubuntu, Cantarell, system-ui, sans-serif";
const MONO =
  "ui-monospace, 'JetBrains Mono', 'Cascadia Code', 'SF Mono', Menlo, Consolas, 'DejaVu Sans Mono', monospace";

/** One green and one blue, for git, for code, in a terminal and for a check that passed. */
const GREEN = '120 204 126';
const BLUE = '108 182 246';

export const colours = {
  ...colorTokens.dark,
  // The ground, and three steps up from it: what stands beside the page, what is pressed or typed
  // in, what lies on top.
  bg: '14 15 18',
  surface: '21 22 27',
  'bg-soft': '27 29 35',
  'surface-raised': '31 33 40',
  line: '56 59 70',
  fg: '220 223 230',
  'fg-strong': '241 243 247',
  'fg-muted': '153 158 171',
  accent: '220 223 230',
  // Under the mouse, and lighter there, as everything is.
  'accent-strong': '241 243 247',
  'accent-fg': '14 15 18',
  // The hues, all about as light as each other: none calls louder than the word beside it.
  'chart-1': BLUE,
  'chart-2': '230 172 86',
  'chart-3': GREEN,
  'chart-4': '236 138 96',
  'chart-5': '212 150 216',
  success: GREEN,
  'success-soft': '24 43 30',
  // Leans to pink: beside this green it is another colour also for who sees no red.
  danger: '240 128 144',
  'danger-soft': '50 27 33',
  info: BLUE,
  warning: '216 186 112',
} as const;

const shadows = {
  xs: '0 1px 2px rgb(0 0 0 / 0.4)',
  sm: '0 2px 6px rgb(0 0 0 / 0.45)',
  md: '0 6px 18px rgb(0 0 0 / 0.5)',
  lg: '0 12px 36px rgb(0 0 0 / 0.6)',
  xl: '0 24px 72px rgb(0 0 0 / 0.7)',
};

// Said for both: the framework takes what a browser has stored from the time when there was a
// switch, `light`, and the choice of the system where no script runs. All of them find this one.
export const brand = defineTheme({
  colors: { light: colours, dark: colours },
  shadows: { light: shadows, dark: shadows },
  radius: { sm: '0.1875rem', md: '0.375rem', lg: '0.5rem', xl: '0.75rem' },
  font: { sans: SANS, mono: MONO, data: SANS },
});
