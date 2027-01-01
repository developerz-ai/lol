import { expect, test } from 'bun:test';
import { pairsOf, wordsOf } from './words';

/** Both lines with what is marked in brackets. */
const marked = (was: string, now: string): readonly [string, string] | undefined => {
  const words = wordsOf(was, now);
  if (words === undefined) return undefined;
  const show = (line: string, marks: readonly (readonly [number, number])[]): string =>
    marks.reduceRight(
      (all, [a, b]) => `${all.slice(0, a)}[${all.slice(a, b)}]${all.slice(b)}`,
      line,
    );
  return [show(was, words.was), show(now, words.now)];
};

test('a changed word is marked as a whole, on both sides', () => {
  expect(marked('const tax = 19;', 'const tax = 20;')).toEqual([
    'const tax = [19];',
    'const tax = [20];',
  ]);
  expect(marked('return first(all);', 'return last(all, 2);')).toEqual([
    'return [first](all);',
    'return [last](all[, 2]);',
  ]);
  expect(marked('let größe = 1;', 'let grösse = 1;')?.[1]).toBe('let [grösse] = 1;');
});

test('what is only there on one side is marked there, also when it is a space', () => {
  expect(marked('call(a);', 'await call(a);')).toEqual(['call(a);', '[await ]call(a);']);
  expect(marked('  a = b;', '    a = b;')).toEqual(['[  ]a = b;', '[    ]a = b;']);
});

test('changed words that stand together are one mark, not one for each of them', () => {
  expect(marked('const all = one two; // of them', 'const all = un deux; // of them')?.[1]).toBe(
    'const all = [un deux]; // of them',
  );
  expect(marked('go(this.first.name, "x")', 'go(that.last.title, "x")')?.[1]).toBe(
    'go([that.last.title], "x")',
  );
  // A bracket stands between two things.
  expect(marked('return all.slice(1);', 'return all.toSpliced(0, 1);')?.[1]).toBe(
    'return all.[toSpliced]([0, ]1);',
  );
});

test('nothing is marked in the same line, in another one, or in one that is packed', () => {
  expect(wordsOf('a b', 'a b')).toBeUndefined();
  expect(wordsOf('import { a } from "b";', '  return total + 1;')).toBeUndefined();
  expect(wordsOf('', 'a')).toBeUndefined();
  const packed = 'a,'.repeat(2000);
  expect(wordsOf(packed, `${packed}b`)).toBeUndefined();
});

test('lines that are alike are pairs, and a line that came between them has none', () => {
  const was = ['  const tax = 19;', '  const free = 40;'];
  const now = ['  const tax = 0.19;', '  // what is free', '  const free = 50;'];
  expect(pairsOf(was, now)).toEqual([
    [0, 0],
    [1, 2],
  ]);
  // One is gone on top and one has come below: they are not held against each other by their place.
  expect(pairsOf(['gone()', 'keep(first, 1)'], ['keep(first, 2)', 'fresh;'])).toEqual([[1, 0]]);
  expect(pairsOf(['', 'a'], ['', 'b'])).toEqual([[0, 0]]);
});

test('without lines that are alike it is their place that counts, if there are as many', () => {
  expect(pairsOf(['one', 'two'], ['abc', 'xyz'])).toEqual([
    [0, 0],
    [1, 1],
  ]);
  expect(pairsOf(['one'], ['abc', 'xyz'])).toEqual([]);
  // More lines than somebody reads word by word.
  const many = Array.from({ length: 21 }, (_, n) => `line ${n}`);
  expect(pairsOf(many, many)).toHaveLength(21);
  expect(pairsOf(many, many.slice(1))).toEqual([]);
});
