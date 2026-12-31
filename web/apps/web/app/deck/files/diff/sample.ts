// Two versions of a file that is made up, for the tests of the view of its changes and its pictures.
const line = (n: number): string => `  item${n}: price(${n}, 'EUR'),`;
const lines = (from: number, to: number): readonly string[] =>
  Array.from({ length: to - from }, (_, n) => line(from + n));

const textOf = (all: readonly string[]): string => `${all.join('\n')}\n`;

/** Four changes: a word of a line, a function more, a line less, and lines that became others. */
export const BASKET = {
  was: textOf([
    "import { price } from './price';",
    '',
    '/** What is in it, and what that costs. */',
    'export const basket = {',
    ...lines(1, 30),
    '};',
    '',
    'export function total(all: readonly Price[]): Price {',
    '  return all.reduce(add, NOTHING);',
    '}',
    '',
    'export function rest(all: readonly Price[]): readonly Price[] {',
    '  // eslint-disable-next-line',
    '  return all.slice(1);',
    '}',
    '',
    'const tax = 19;',
    'const free = 40;',
    'const post = tax + free;',
  ]),
  now: textOf([
    "import { price } from './price';",
    '',
    '/** What is in it, and what that costs. */',
    'export const basket = {',
    ...lines(1, 14),
    "  item14: price(14, 'USD'),",
    ...lines(15, 30),
    '};',
    '',
    'export function total(all: readonly Price[]): Price {',
    '  return all.reduce(add, NOTHING);',
    '}',
    '',
    'export function first(all: readonly Price[]): Price | undefined {',
    '  return all[0];',
    '}',
    '',
    'export function rest(all: readonly Price[]): readonly Price[] {',
    '  return all.toSpliced(0, 1);',
    '}',
    '',
    'const tax = 0.19;',
    'export const post = (sum: number): number => (sum > 40 ? 0 : 4.9 * (1 + tax));',
  ]),
};

/** All of it is another one: 8,000 lines on both sides. */
const REWRITTEN = {
  was: textOf(lines(0, 8000)),
  now: textOf(Array.from({ length: 8000 }, (_, n) => `  "item-${n}": cost("${n * 7}"),`)),
};

export interface Scene {
  readonly was: string;
  readonly now: string;
  readonly isNew?: boolean;
}

/** What a picture and a test ask for by name. */
export const SCENES = {
  basket: BASKET,
  fresh: { was: '', now: BASKET.now, isNew: true },
  gone: { was: BASKET.was, now: '' },
  same: { was: BASKET.was, now: BASKET.was },
  rewritten: REWRITTEN,
} as const satisfies Readonly<Record<string, Scene>>;

export type SceneName = keyof typeof SCENES;
