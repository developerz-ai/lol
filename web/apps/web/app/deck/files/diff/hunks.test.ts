import { expect, test } from 'bun:test';
import { gen, property } from '@ultimat3/testing';
import { type Hunk, hunksOf, linesOf, markOf } from './hunks';

/** Where a line begins in a text; past the last one it is the end. */
const placeOf = (text: string, line: number): number => {
  let at = 0;
  for (let n = 0; n < line && at < text.length; n += 1)
    at = text.indexOf('\n', at) + 1 || text.length;
  return at;
};

/** The text now with this one change taken out again: what the changes are right by. */
const applied = (was: string, now: string, hunk: Hunk): string =>
  now.slice(0, placeOf(now, hunk.now[0])) +
  was.slice(placeOf(was, hunk.was[0]), placeOf(was, hunk.was[1])) +
  now.slice(placeOf(now, hunk.now[1]));

const text = (...lines: readonly string[]): string => lines.map((line) => `${line}\n`).join('');

/** The changes as somebody reads them: `-` is gone, `+` is new. */
const read = (was: string, now: string): readonly string[] =>
  hunksOf(was, now).map((hunk) =>
    [
      ...linesOf(was)
        .slice(...hunk.was)
        .map((line) => `-${line}`),
      ...linesOf(now)
        .slice(...hunk.now)
        .map((line) => `+${line}`),
    ].join('|'),
  );

/** The text now, made from the text before and the changes alone. */
const redone = (was: string, now: string, hunks: readonly Hunk[]): string =>
  // From below: what is above a change stays where it is.
  hunks
    .toReversed()
    .reduce((all, hunk) => applied(now, all, { was: hunk.now, now: hunk.was }), was);

const isTidy = (was: string, now: string, hunks: readonly Hunk[]): boolean =>
  hunks.every((hunk, n) => {
    const before = hunks[n - 1] ?? { was: [0, 0], now: [0, 0] };
    const same = hunk.was[0] - before.was[1];
    return (
      same === hunk.now[0] - before.now[1] &&
      same >= (n === 0 ? 0 : 1) &&
      hunk.was[1] - hunk.was[0] + hunk.now[1] - hunk.now[0] > 0 &&
      hunk.was[1] <= linesOf(was).length &&
      hunk.now[1] <= linesOf(now).length
    );
  });

test('the same text has no change, and a line of either text is found where it is another', () => {
  expect(hunksOf('', '')).toEqual([]);
  expect(hunksOf('a\nb\n', 'a\nb\n')).toEqual([]);
  const was = text('a', 'b', 'c', 'd', 'e');
  expect(hunksOf(was, text('a', 'x', 'y', 'c', 'e', 'f'))).toEqual([
    { was: [1, 2], now: [1, 3] },
    { was: [3, 4], now: [4, 4] },
    { was: [5, 5], now: [5, 6] },
  ]);
});

test('the empty text has no line, and a last line without an end is one, but another one', () => {
  expect([linesOf(''), linesOf('\n'), linesOf('a'), linesOf('a\n'), linesOf('a\n\n')]).toEqual([
    [],
    [''],
    ['a'],
    ['a'],
    ['a', ''],
  ]);
  expect(hunksOf('', 'a\nb')).toEqual([{ was: [0, 0], now: [0, 2] }]);
  expect(hunksOf('a\nb\n', '')).toEqual([{ was: [0, 2], now: [0, 0] }]);
  const [hunk] = hunksOf('a\nb', 'a\nb\n') as [Hunk];
  expect(hunk).toEqual({ was: [1, 2], now: [1, 2] });
  expect(applied('a\nb', 'a\nb\n', hunk)).toBe('a\nb');
});

test('the changes make one text of the other, whatever was done to it', () => {
  // Few kinds of lines, so that many of them are alike: that is what a comparison trips over.
  const line = gen.oneOf(['', '}', '  }', 'a', 'b', '  a', '  b', 'c']);
  const lines = gen.array(line, { maxLength: 40 });
  const end = gen.oneOf(['\n', '']);
  const texts = gen.tuple(lines, lines, end, end);
  property(
    texts,
    ([was, now, wasEnd, nowEnd]) => {
      const [before, after] = [was.join('\n') + wasEnd, now.join('\n') + nowEnd];
      const hunks = hunksOf(before, after);
      expect(redone(before, after, hunks)).toBe(after);
      expect(isTidy(before, after, hunks)).toBe(true);
    },
    { runs: 600 },
  );
});

test('edits in a file are found, each rolled back alone leaves the others', () => {
  const fresh = gen.array(gen.oneOf(['new', '', '  }']), { maxLength: 4 });
  const edit = gen.tuple(gen.int(0, 59), gen.int(0, 4), fresh);
  const edits = gen.tuple(gen.int(1, 60), gen.array(edit, { minLength: 1, maxLength: 5 }));
  property(edits, ([size, all]) => {
    const lines = Array.from({ length: size }, (_, n) => (n % 5 === 0 ? '  }' : `  line ${n}`));
    const was = text(...lines);
    const later = all.reduce((now, [at, gone, more]) => now.toSpliced(at, gone, ...more), lines);
    let now = text(...later);
    expect(redone(was, now, hunksOf(was, now))).toBe(now);
    for (let hunks = hunksOf(was, now); hunks.length > 0; hunks = hunksOf(was, now)) {
      const [first, ...others] = hunks as [Hunk, ...Hunk[]];
      now = applied(was, now, first);
      const by = first.was[1] - first.was[0] - (first.now[1] - first.now[0]);
      // Those that are left are the same changes, so much further down.
      expect(redone(was, now, hunksOf(was, now))).toBe(now);
      expect(hunksOf(was, now).length).toBeLessThanOrEqual(hunks.length - 1);
      const moved = others.map(({ was: a, now: b }) => ({ was: a, now: [b[0] + by, b[1] + by] }));
      expect(redone(was, now, moved as unknown as readonly Hunk[])).toBe(now);
    }
    expect(now).toBe(was);
  });
});

test('a function that was added begins at its head, not at the brace before it', () => {
  const [a, b, c] = ['a', 'b', 'c'].map((name) => [`function ${name}() {`, `  ${name}();`, '}']);
  const all = [a, b, c] as [string[], string[], string[]];
  const spaced = all.map((each) => [...each, '']);
  expect(read(text(...all[0], ...all[2]), text(...all.flat()))).toEqual([
    '+function b() {|+  b();|+}',
  ]);
  const [first = [], second = [], third = []] = spaced;
  expect(read(text(...first, ...third), text(...spaced.flat()))).toEqual([
    '+function b() {|+  b();|+}|+',
  ]);
  // At the end of the file the empty line before it came with it.
  expect(read(text(...all[0]), text(...first, ...all[1]))).toEqual([
    '+|+function b() {|+  b();|+}',
  ]);
  // The same when it goes.
  expect(read(text(...first, ...second, ...third), text(...first, ...third))).toEqual([
    '-function b() {|-  b();|-}|-',
  ]);
});

test('a block in a block is taken as one, by its indent', () => {
  const was = text('class A {', '  a() {', '    a;', '  }', '}');
  const now = text('class A {', '  a() {', '    a;', '  }', '', '  b() {', '    b;', '  }', '}');
  expect(read(was, now)).toEqual(['+|+  b() {|+    b;|+  }']);
  const python = ['def a():', '\ta', '', 'def c():', '\tc'];
  expect(read(text(...python), text(...python.toSpliced(3, 0, 'def b():', '\tb', '')))).toEqual([
    '+def b():|+\tb|+',
  ]);
});

test('among equal lines a change is moved up to where a block begins', () => {
  // By how far out its first line is.
  expect(
    read(
      text('if x:', '  a', 'if x:', '  b'),
      text('if x:', '  a', 'if x:', '  c', 'if x:', '  b'),
    ),
  ).toEqual(['+if x:|+  c']);
  // By what only closes the block before it.
  expect(read(text('x', '  y', 'end'), text('x', '  y', '}', 'x', '  y', 'end'))).toEqual([
    '+x|+  y|+}',
  ]);
  // By the empty line above it.
  expect(read(text('', 'p', 'x'), text('', 'p', 'q', '', 'p', 'x'))).toEqual(['+p|+q|+']);
});

test('of lines that are all alike the last ones are the new ones, and two changes that touch are one', () => {
  expect(hunksOf(text('a', 'a'), text('a', 'a', 'a', 'a'))).toEqual([{ was: [2, 2], now: [2, 4] }]);
  // The second `x` could be either of two: beside the other change it is one with it.
  expect(hunksOf(text('q', 'x', 'z'), text('p', 'x', 'x', 'z'))).toHaveLength(1);
  expect(hunksOf(text('a', 'x', 'q', 'z'), text('a', 'x', 'x', 'p', 'z'))).toEqual([
    { was: [2, 3], now: [2, 4] },
  ]);
  expect(hunksOf(text('q', 'x', 'x', 'z'), text('p', 'x', 'z'))).toHaveLength(1);
  expect(hunksOf(text('x', 'x', 'q', 'z'), text('x', 'p', 'z'))).toHaveLength(1);
  // A long run of empty lines is not looked through for each of its places.
  const many = Array.from({ length: 3000 }, () => '');
  expect(hunksOf(text('a', ...many), text('a', ...many, ...many))).toHaveLength(1);
});

test('the gutter has a colour for each change, and of a removal the line it was before', () => {
  const was = text('a', 'b', 'c', 'd', 'e');
  const now = text('new', 'a', 'B', 'c', 'e');
  expect(hunksOf(was, now).map(markOf)).toEqual([
    { kind: 'added', lines: [0, 1] },
    { kind: 'changed', lines: [2, 3] },
    { kind: 'removed', lines: [4, 4] },
  ]);
  expect(hunksOf('a\nb\n', 'a\n').map(markOf)).toEqual([{ kind: 'removed', lines: [1, 1] }]);
});

/** As a file of 8,000 lines and 256 KB has them, a fifth of them alike. */
const large = (salt: number): readonly string[] =>
  Array.from({ length: 8000 }, (_, n) =>
    n % 5 === 0 ? '  }' : `  const value${(n * 7919 + salt) % 100_003} = read('${n % 97}');`,
  );

test('a few edits in a large file are found, however it was changed besides', () => {
  const was = large(0);
  const now = [7902, 4001, 2001, 101].reduce((all, at) => all.toSpliced(at, 1, 'x', 'y'), was);
  expect(hunksOf(text(...was), text(...now)).map((hunk) => hunk.was[0])).toEqual([
    101, 2001, 4001, 7902,
  ]);
  // More edits than are looked for in one go: lines that are there once hold the rest in place.
  const [head, tail] = [was.slice(0, 4000), was.slice(4000)];
  const every = (lines: readonly string[]) =>
    lines.flatMap((line, n) => (n % 3 ? [line] : ['', line]));
  const many = text(...every(head), ...every(tail));
  const hunks = hunksOf(text(...was), many);
  expect(redone(text(...was), many, hunks)).toBe(many);
  expect(hunks.length).toBeGreaterThan(2000);
});

test('hundreds of changes among lines that are all there many times are each their own', () => {
  const block = (n: number, b: string): readonly string[] => ['a', n % 2 === 0 ? b : 'b'];
  const all = (b: string) => Array.from({ length: 600 }, (_, n) => block(n, b)).flat();
  const [was, now] = [text(...all('b')), text(...all('c'))];
  const hunks = hunksOf(was, now);
  expect(hunks).toHaveLength(300);
  expect(hunks.every((hunk) => hunk.was[1] - hunk.was[0] === 1)).toBe(true);
  expect(applied(was, now, hunks[7] as Hunk).split('c')).toHaveLength(300);
  // With lines that came and went besides, from one end to the other.
  const more = text(...all('c').flatMap((line, n) => (n % 7 === 0 ? [line, 'a'] : [line])));
  expect(redone(was, more, hunksOf(was, more))).toBe(more);
  expect(hunksOf(was, more).length).toBeGreaterThan(250);
});

test.each([
  ['another file', large(50_000)],
  ['its halves changed over', [...large(0).slice(4000), ...large(0).slice(0, 4000)]],
  ['its lines from below', large(0).toReversed()],
  ['sorted', large(0).toSorted()],
  [
    'few kinds of lines',
    large(0).map((_, n) => ['a', '', 'b', '}'][(n * n * 31 + (n >> 3)) % 4] ?? ''),
  ],
])('no pair of texts takes long: %s', (_, lines) => {
  const [was, now] = [text(...large(0)), text(...lines)];
  hunksOf(was, now);
  const begin = performance.now();
  const hunks = hunksOf(was, now);
  // Some 10 ms; the rest is for a machine that does other things too.
  expect(performance.now() - begin).toBeLessThan(250);
  expect(redone(was, now, hunks)).toBe(now);
});
