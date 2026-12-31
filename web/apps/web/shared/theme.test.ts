// The brand the boot inlines: `defineTheme` has already refused a pair below WCAG AA at import.
// Here is what only this app puts on each other, measured from the colours as they are.
import { join } from 'node:path';
import { expect, unitTest } from '@ultimat3/testing';
import { AA_TEXT, contrastRatio, THEME_ROLES } from '@ultimat3/ui';
import { config } from '../../../app.config';
import { themeOf } from '../app/deck/term/theme';
import { brand, colours } from './theme';

type Rgb = readonly [number, number, number];
type Role = keyof typeof colours;

const rgb = (channels: string): Rgb => {
  const [r = 0, g = 0, b = 0] = channels.split(' ').map(Number);
  return [r, g, b];
};
/** `share` of one over the other, as a browser paints it. */
const over = (top: string, ground: string, share: number): string => {
  const [a, b] = [rgb(top), rgb(ground)];
  return a.map((each, at) => Math.round(each * share + (b[at] ?? 0) * (1 - share))).join(' ');
};
const hex = (channels: string): string =>
  `#${rgb(channels)
    .map((each) => each.toString(16).padStart(2, '0'))
    .join('')}`;

const GROUNDS = ['bg', 'surface', 'bg-soft', 'surface-raised'] as const;
/** Of code, of git and of the signs of files; the two between are mixed in `files.module.scss`. */
const HUES: Readonly<Record<string, string>> = {
  blue: colours['chart-1'],
  green: colours['chart-3'],
  purple: colours['chart-5'],
  orange: over(colours['chart-2'], colours['chart-4'], 0.5),
  teal: over(colours['chart-1'], colours['chart-3'], 0.5),
  red: colours.danger,
};
const INKS = { ...HUES, text: colours.fg, quiet: colours['fg-muted'] };

/** Every pair that is hard to read, by its names. */
const faint = (
  inks: Readonly<Record<string, string>>,
  grounds: Readonly<Record<string, string>>,
  least = AA_TEXT,
): string[] =>
  Object.entries(grounds).flatMap(([ground, below]) =>
    Object.entries(inks)
      .filter(([, ink]) => contrastRatio(ink, below) < least)
      .map(([name, ink]) => `${name} on ${ground}: ${contrastRatio(ink, below).toFixed(2)}`),
  );

const linear = (channel: number): number => {
  const share = channel / 255;
  return share <= 0.04045 ? share / 12.92 : ((share + 0.055) / 1.055) ** 2.4;
};
const lab = ([r, g, b]: Rgb): Rgb => {
  const f = (t: number): number =>
    t > 216 / 24389 ? Math.cbrt(t) : (24389 / 27 / 116) * t + 4 / 29;
  const x = f((0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047);
  const y = f(0.2126 * r + 0.7152 * g + 0.0722 * b);
  const z = f((0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883);
  return [116 * y - 16, 500 * (x - y), 200 * (y - z)];
};
/** How somebody sees it who has no cones for red, or none for green (Machado and others, 2009). */
const SEEN = {
  everybody: [1, 0, 0, 0, 1, 0, 0, 0, 1],
  'without red': [0.152, 1.053, -0.205, 0.115, 0.786, 0.099, -0.004, -0.048, 1.052],
  'without green': [0.367, 0.861, -0.228, 0.28, 0.673, 0.047, -0.012, 0.043, 0.969],
} as const;
const seenBy = (who: keyof typeof SEEN, channels: string): Rgb => {
  const light = rgb(channels).map(linear);
  const row = (at: number): number =>
    light.reduce((sum, each, col) => sum + each * (SEEN[who][at * 3 + col] ?? 0), 0);
  const [r, g, b] = [row(0), row(1), row(2)].map((each) => Math.min(1, Math.max(0, each)));
  return lab([r ?? 0, g ?? 0, b ?? 0]);
};
/** ΔE of 1976: 2.3 is the least one sees, 10 is plain on thin letters. */
const apart = (who: keyof typeof SEEN, one: string, other: string): number => {
  const [a, b] = [seenBy(who, one), seenBy(who, other)];
  return Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
};

unitTest('there is one look, whatever a browser has stored or a system prefers', () => {
  const blocks = brand.css.split(/\n\n/).filter((block) => block.includes('--color-bg:'));
  // The page as it is, with `light` stored, on a dark system without a script, with `dark` stored.
  expect(blocks.map((block) => block.split(' {')[0])).toEqual([
    ':root',
    "html[data-theme='light']",
    '@media (prefers-color-scheme: dark)',
    "html[data-theme='dark']",
  ]);
  const said = (block: string) =>
    [...block.matchAll(/--(?:color|shadow)-[\w-]+: [^;]+;/g)].map(([line]) => line);
  for (const block of blocks) expect(said(block)).toEqual(said(blocks[0] ?? ''));
  // None is left to the framework, whose own for `light` is another.
  const aliases = ['link', 'link-strong', 'nav-active', 'focus'];
  expect(THEME_ROLES.filter((role) => !(role in colours))).toEqual(aliases as never);
  expect(config.theme.defaultMode).toBe('dark');
});

unitTest('what can be pressed is ink: no accent has a hue', () => {
  for (const role of ['accent', 'accent-strong', 'fg', 'line', ...GROUNDS] as const) {
    const [r, g, b] = rgb(colours[role]);
    // All lean the same way, to blue, and none so far that it is a colour.
    expect(b).toBeGreaterThan(r);
    expect(b - r).toBeLessThan(20);
    expect(g).toBeGreaterThanOrEqual(r);
  }
});

unitTest('each ground is a step above the one before it', () => {
  for (const [at, role] of GROUNDS.entries()) {
    const below = GROUNDS[at - 1];
    if (below !== undefined) expect(rgb(colours[role])[0]).toBeGreaterThan(rgb(colours[below])[0]);
  }
});

unitTest('code, the names of files and quiet words are read on every ground', () => {
  const grounds = Object.fromEntries(GROUNDS.map((role) => [role, colours[role]]));
  expect(faint(INKS, grounds)).toEqual([]);
});

unitTest('they are read on lines that came and lines that went, too', () => {
  const grounds = Object.fromEntries(
    [0.12, 0.2].flatMap((share) => [
      [`added ${share}`, over(colours['chart-3'], colours.bg, share)],
      [`removed ${share}`, over(colours.danger, colours.bg, share)],
    ]),
  );
  expect(faint(INKS, grounds)).toEqual([]);
  // The word that changed, in such a line (`files/diff/diff.module.scss`): colour over colour. No hue
  // is read on that, so it is written in ink.
  const added = over(colours['chart-3'], colours.bg, 0.1);
  const removed = over(colours.danger, colours.bg, 0.1);
  const words = {
    'an added word': over(colours['chart-3'], added, 0.32),
    'a removed word': over(colours.danger, removed, 0.36),
  };
  expect(faint({ ink: colours['fg-strong'] }, words)).toEqual([]);
  expect(contrastRatio(words['an added word'], added)).toBeGreaterThan(1.7);
  expect(contrastRatio(words['a removed word'], removed)).toBeGreaterThan(1.7);
});

unitTest('what is selected keeps its colours and is read', () => {
  const grounds = { selected: over(colours['chart-1'], colours.bg, 0.25) };
  expect(faint({ ...HUES, text: colours.fg }, grounds)).toEqual([]);
  expect(contrastRatio(grounds.selected, colours.bg)).toBeGreaterThan(1.5);
});

unitTest('no hue is louder than the other', () => {
  const lightness = Object.values(HUES).map((each) => lab(rgb(each).map(linear) as never)[0]);
  expect(Math.max(...lightness) - Math.min(...lightness)).toBeLessThan(10);
});

unitTest('changed, new and gone are three colours, also for who sees red or green badly', () => {
  const { blue = '', green = '', red = '' } = HUES;
  for (const who of Object.keys(SEEN) as (keyof typeof SEEN)[]) {
    expect(apart(who, blue, green)).toBeGreaterThan(30);
    expect(apart(who, blue, red)).toBeGreaterThan(30);
    expect(apart(who, green, red)).toBeGreaterThan(12);
  }
});

unitTest('the colours of a terminal are read as text and as what stands under text', () => {
  const theme = themeOf((name) => colours[name as Role]);
  const channels = (colour: string | undefined): string =>
    (colour ?? '').match(/\d+/g)?.slice(0, 3).join(' ') ?? '';
  const names = ['Red', 'Green', 'Yellow', 'Blue', 'Magenta', 'Cyan'] as const;
  const eight = names.flatMap((name) => [
    [name, channels(theme[name.toLowerCase() as 'red'])],
    [`bright ${name}`, channels(theme[`bright${name}`])],
  ]);
  const inks = Object.fromEntries(eight) as Record<string, string>;
  const [ground, black] = [channels(theme.background), channels(theme.black)];
  // `git diff`, `ls`; the comments of an editor are bright black.
  expect(
    faint({ ...inks, 'bright black': channels(theme.brightBlack) }, { 'the terminal': ground }),
  ).toEqual([]);
  // The head of `htop`, its row, a folder that anybody may write to in `ls`: black on a colour.
  expect(faint({ black }, inks)).toEqual([]);
  // A folder and a link beside each other in `ls`.
  expect(apart('everybody', inks.Blue ?? '', inks.Cyan ?? '')).toBeGreaterThan(20);
});

unitTest('DESIGN.md names the colours as they are', async () => {
  const design = await Bun.file(join(import.meta.dir, '../DESIGN.md')).text();
  const named = new Set(design.match(/\b\d{1,3} \d{1,3} \d{1,3}\b/g));
  // The highlighter is no role (`global.scss`).
  named.delete('255 225 74');
  const own = new Set<string>(Object.values(colours));
  expect([...named].filter((each) => !own.has(each))).toEqual([]);
  const told = [...GROUNDS, 'line', 'fg', 'fg-strong', 'fg-muted', 'chart-1', 'chart-3', 'chart-5'];
  for (const role of [...told, 'success', 'danger'] as const) {
    expect(named.has(colours[role as Role])).toBe(true);
  }
});

unitTest('what is painted before there is a stylesheet has the colours of the page', async () => {
  const ground = hex(colours.bg);
  const install = { themeColor: ground, backgroundColor: ground };
  expect(config.pwa.colors).toEqual({ light: install, dark: install });
  for (const name of ['404', '500']) {
    const html = await Bun.file(join(import.meta.dir, `../site/errors/${name}.html`)).text();
    const own = [...html.matchAll(/--([\w-]+): (#\w+);/g)].map(([, role, value]) => [role, value]);
    expect(Object.fromEntries(own)).toEqual({
      bg: ground,
      strong: hex(colours['fg-strong']),
      muted: hex(colours['fg-muted']),
      button: hex(colours.accent),
      'on-button': hex(colours['accent-fg']),
    });
    expect(html).toContain('<meta name="color-scheme" content="dark">');
  }
});
