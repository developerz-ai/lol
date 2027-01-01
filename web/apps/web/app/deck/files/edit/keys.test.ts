import { expect, test } from 'bun:test';
import { back, comment, type Edit, further, move, newLine, signsOf, stepOf } from './keys';

/** `|` is the caret; two of them are the ends of what is marked. */
const read = (drawn: string) => {
  const [one = '', two, three] = drawn.split('|');
  const text = drawn.replaceAll('|', '');
  const from = one.length;
  return { text, marked: { from, to: three === undefined ? from : from + (two ?? '').length } };
};
const draw = (text: string, edit: Edit | undefined): string => {
  if (edit === undefined) return 'nothing';
  const next = text.slice(0, edit.from) + edit.text + text.slice(edit.to);
  const { from, to } = edit.select;
  const middle = from === to ? '' : `${next.slice(from, to)}|`;
  return `${next.slice(0, from)}|${middle}${next.slice(to)}`;
};
type Key = (text: string, marked: { from: number; to: number }) => Edit | undefined;
const press = (key: Key, drawn: string): string => {
  const { text, marked } = read(drawn);
  return draw(text, key(text, marked));
};

test('what one level is comes from the file, else from its language', () => {
  expect(stepOf('a {\n  b {\n    c\n  }\n}', undefined)).toBe('  ');
  expect(stepOf('def f():\n    a\n    if b:\n        c\n', 'script')).toBe('    ');
  expect(stepOf('a:\n\tb\n\n\t\tc\n', 'script')).toBe('\t');
  // The stars of a comment and what is lined up under a bracket are no levels.
  expect(stepOf('/**\n * a\n */\nf(a,\n            b)\n', 'script')).toBe('  ');
  expect([stepOf('', 'go'), stepOf('', 'python'), stepOf('', 'script')]).toEqual([
    '\t',
    '    ',
    '  ',
  ]);
});

test('Tab goes up to the next level, or takes the marked lines further in', () => {
  const two: Key = (text, marked) => further(text, marked, '  ');
  expect(press(two, '|a')).toBe('  |a');
  expect(press(two, 'abc|')).toBe('abc |');
  expect(press((text, marked) => further(text, marked, '\t'), 'a|b')).toBe('a\t|b');
  expect(press(two, 'a\n|b\n\nc|\nd')).toBe('a\n|  b\n\n  c|\nd');
  // No more than the beginning of the last line is marked: it is not meant.
  expect(press(two, '|a\n|b')).toBe('|  a\n|b');
  expect(press(two, 'a|b|c')).toBe('  a|b|c');
});

test('Shift and Tab bring lines out by one level, and no further than there is', () => {
  const four: Key = (text, marked) => back(text, marked, '    ');
  expect(press(four, '      a|b')).toBe('  a|b');
  expect(press(four, '  a|b')).toBe('a|b');
  expect(press(four, ' | a')).toBe('|a');
  expect(press(four, '\t\ta|')).toBe('\ta|');
  expect(press(four, '|    a\nb\n  c|')).toBe('|a\nb\nc|');
  expect(press(four, 'a|')).toBe('nothing');
});

test('Enter keeps how far in a line is, and goes further after what opens something', () => {
  const enter: Key = (text, marked) => newLine(text, marked, '  ', 'script');
  expect(press(enter, '  a;|')).toBe('  a;\n  |');
  expect(press(enter, '  if (a) {|')).toBe('  if (a) {\n    |');
  expect(press(enter, 'f(|)')).toBe('f(\n  |\n)');
  expect(press(enter, 'case 1: |')).toBe('case 1: \n  |');
  expect(press(enter, '    |  a')).toBe('    \n    |  a');
  expect(press(enter, '  a|b|c')).toBe('  a\n  |c');
  // In a sentence it opens nothing.
  expect(press((text, marked) => newLine(text, marked, '  ', 'markdown'), 'So:|')).toBe('So:\n|');
});

test('lines are taken out with the sign of their language, and put back', () => {
  const of =
    (name: string, language: Parameters<typeof signsOf>[1]): Key =>
    (text, marked) => {
      const signs = signsOf(name, language);
      return signs && comment(text, marked, signs);
    };
  const script = of('a.ts', 'script');
  expect(press(script, '  a|b')).toBe('  // a|b');
  expect(press(script, '  // a|b')).toBe('  a|b');
  expect(press(script, '  //a|b')).toBe('  a|b');
  expect(press(script, '|  a\n\n    b|')).toBe('|  // a\n\n  //   b|');
  expect(press(script, '|  // a\n\n  //   b|')).toBe('|  a\n\n    b|');
  // One of them is not out yet: all go, and come back as they were.
  expect(press(script, '|// a\nb|')).toBe('|// // a\n// b|');
  expect(press(script, '|')).toBe('// |');
  expect(press(of('a.css', 'style'), '  a: b|;')).toBe('  /* a: b|; */');
  expect(press(of('a.css', 'style'), '  /* a: b|; */ ')).toBe('  a: b|;');
  expect(press(of('a.html', 'markup'), '<p>|')).toBe('<!-- <p>| -->');
  expect(press(of('a.html', 'markup'), '<!--<p>-->|')).toBe('<p>|');
  expect(press(of('a.py', 'python'), 'a|')).toBe('# a|');
  expect(press(of('a.sql', 'sql'), 'a|')).toBe('-- a|');
  // One language has two of them.
  expect(press(of('a.tf', 'graph'), 'a|')).toBe('# a|');
  expect(press(of('a.proto', 'graph'), 'a|')).toBe('// a|');
  expect(press(of('a.txt', undefined), 'a|')).toBe('nothing');
  expect(press(of('a.diff', 'diff'), 'a|')).toBe('nothing');
});

test('lines go up and down with what is marked in them, and not out of the file', () => {
  const up: Key = (text, marked) => move(text, marked, -1);
  const down: Key = (text, marked) => move(text, marked, 1);
  expect(press(up, 'a\nb|c\nd')).toBe('b|c\na\nd');
  expect(press(down, 'a\nb|c\nd')).toBe('a\nd\nb|c');
  expect(press(down, '|a\nb|\nlong')).toBe('long\n|a\nb|');
  expect(press(up, 'long\n|a\nb\n|c')).toBe('|a\nb\n|long\nc');
  expect(press(down, 'a|\n')).toBe('\na|');
  expect([press(up, 'a|\nb'), press(down, 'a\nb|')]).toEqual(['nothing', 'nothing']);
});

test('lines change places with nothing added or lost, also where the first one is empty', () => {
  for (const text of ['\na\nb\n', 'a\nb\nc', 'a\n\nb\n', '\n\na']) {
    for (let from = 0; from <= text.length; from += 1) {
      for (const way of [1, -1] as const) {
        const edit = move(text, { from, to: from }, way);
        if (edit === undefined) continue;
        const next = text.slice(0, edit.from) + edit.text + text.slice(edit.to);
        expect(next.split('\n').toSorted()).toEqual(text.split('\n').toSorted());
      }
    }
  }
});

test('any number of lines is taken out at once', () => {
  // Chrome ends a call with some 125,000 arguments, Bun one with a million.
  const text = 'x\n'.repeat(1_100_000);
  const edit = comment(text, { from: 0, to: text.length }, ['#', '']);
  expect(edit?.text.length).toBe(4 * 1_100_000 - 1);
});
