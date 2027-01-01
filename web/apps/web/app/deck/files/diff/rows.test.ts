import { expect, test } from 'bun:test';
import { type Hunk, hunksOf, type Lines, linesOf } from './hunks';
import { groupsOf, type Part, partsOf, type Row, wordsIn } from './rows';

const text = (lines: readonly string[]): string => lines.map((line) => `${line}\n`).join('');
const file = (size: number): readonly string[] =>
  Array.from({ length: size }, (_, n) => `line ${n}`);

const parts = (
  was: string,
  now: string,
  more: { readonly isWide?: boolean; readonly opened?: readonly Lines[] } = {},
): readonly Part[] =>
  partsOf({
    was: linesOf(was),
    now: linesOf(now),
    hunks: hunksOf(was, now),
    opened: more.opened ?? [],
    isWide: more.isWide ?? false,
  });

const rowsIn = (part: Part): readonly Row[] => {
  if (part.kind === 'fold') return [];
  return part.kind === 'same' ? part.rows : part.chunks.flatMap(({ rows }) => rows);
};

/** `was/now`, as the numbers beside the lines say it; a fold as what it hides. */
const read = (all: readonly Part[]): readonly string[] =>
  all.flatMap((part) =>
    part.kind === 'fold'
      ? [`${part.lines[0] + 1}…${part.lines[1]}`]
      : rowsIn(part).map(({ was, now, isSame }) => {
          const [a, b] = [was, now].map((line) => (line === undefined ? '' : `${line + 1}`));
          return `${isSame ? '' : '*'}${a}/${b}`;
        }),
  );

test('in one column what is gone stands over what came, between the lines around it', () => {
  const was = file(5);
  const now = was.toSpliced(2, 1, 'x', 'y');
  expect(read(parts(text(was), text(now)))).toEqual([
    ...['1/1', '2/2'],
    ...['*3/', '*/3', '*/4'],
    ...['4/5', '5/6'],
  ]);
});

test('side by side two versions of a line are on one row, and the rest is filled up', () => {
  const was = ['a', 'const tax = 19;', 'const free = 40;', 'z'];
  const now = ['a', 'const tax = 20;', '// free', '// or not', 'const free = 50;', 'z'];
  const all = parts(text(was), text(now), { isWide: true });
  expect(read(all)).toEqual(['1/1', '*2/2', '*/3', '*/4', '*3/5', '4/6']);
  expect(all.flatMap(rowsIn).map(({ pair }) => pair?.join('-') ?? '')).toEqual([
    ...['', '1-1', '', '', '2-4', ''],
  ]);
  // Without a version of each other they stand beside each other all the same.
  expect(read(parts('one\n', 'abc\nxyz\n', { isWide: true }))).toEqual(['*1/1', '*/2']);
  expect(read(parts('a\nb\nc\n', 'a\n', { isWide: true }))).toEqual(['1/1', '*2/', '*3/']);
});

test('a pair is known in one column too: its words are compared there', () => {
  const [, hunk] = parts('a\ntax = 19;\n', 'a\ntax = 20;\n') as [Part, Part];
  expect(rowsIn(hunk).map(({ pair }) => pair)).toEqual([
    [1, 1],
    [1, 1],
  ]);
});

test('lines nobody changed are folded but for three around a change, when they are more than eight', () => {
  const was = file(60);
  const now = was.with(20, 'x').with(29, 'y').with(39, 'z');
  expect(read(parts(text(was), text(now)))).toEqual([
    // On top there is nothing above that three lines would be for.
    '1…17',
    ...['18/18', '19/19', '20/20', '*21/', '*/21'],
    // Eight between two changes are all there.
    ...['22/22', '23/23', '24/24', '25/25', '26/26', '27/27', '28/28', '29/29'],
    ...['*30/', '*/30', '31/31', '32/32', '33/33', '34…36', '37/37', '38/38', '39/39'],
    ...['*40/', '*/40', '41/41', '42/42', '43/43', '44…60'],
  ]);
});

test('what was unfolded stays so, also when a change comes into the middle of it', () => {
  const was = file(100);
  const now = was.with(50, 'x');
  const opened: readonly Lines[] = [[0, 47]];
  const all = parts(text(was), text(now), { opened });
  expect(read(all).slice(0, 2)).toEqual(['1/1', '2/2']);
  expect(read(all).at(-1)).toBe('55…100');
  const later = read(parts(text(was), text(now.toSpliced(20, 0, 'new')), { opened }));
  expect(later.filter((row) => row.includes('…'))).toEqual(['55…100']);
  expect(later).toContain('*/21');
  // Once the change is gone what was hidden beside it is a fold of its own; two lines are none.
  expect(read(parts(text(was), text(was.with(90, 'x')), { opened }))[47]).toBe('48…87');
  const nearly: readonly Lines[] = [
    [0, 20],
    [22, 47],
  ];
  expect(read(parts(text(was), text(now), { opened: nearly })).slice(0, 47)).not.toContain('21…22');
});

test('a new file is one change without a fold, and so is one that is gone', () => {
  const all = text(file(200));
  const [fresh, ...others] = parts('', all) as [Part];
  expect(others).toEqual([]);
  expect(read([fresh]).at(-1)).toBe('*/200');
  // Not all of it is laid out at once.
  expect(fresh.kind === 'hunk' && fresh.chunks.map(({ rows }) => rows.length)).toEqual([
    80, 80, 40,
  ]);
  expect(read(parts(all, '')).at(-1)).toBe('*200/');
});

test('a row keeps its key when lines come above it, below it and into its own change', () => {
  const was = file(300);
  const now = was.toSpliced(150, 2, 'a', 'b', 'b');
  const opened: readonly Lines[] = [[0, 300]];
  const keys = (text_: readonly string[]): ReadonlyMap<string, string> =>
    new Map(
      parts(text(was), text(text_), { opened }).flatMap((part) => {
        const chunks = part.kind === 'hunk' ? part.chunks : part.kind === 'same' ? [part] : [];
        const own = part.kind === 'hunk' ? `${part.key} ` : '';
        return chunks.flatMap((chunk) =>
          chunk.rows.map(({ key, was: a, now: b }): [string, string] => [
            `${own}${chunk.key}/${key}`,
            (b === undefined ? was[a ?? 0] : text_[b]) ?? '',
          ]),
        );
      }),
    );
  const before = keys(now);
  expect(before.size).toBe(303);
  const kept = (after: ReadonlyMap<string, string>): number =>
    [...before].filter(([key, words]) => after.get(key) === words).length;
  // A line more on top, below, and in the middle of the change: all the others are who they were,
  // but for those of one chunk that is cut in two.
  expect(kept(keys(['new', ...now]))).toBe(303);
  expect(kept(keys([...now, 'new']))).toBe(303);
  expect(kept(keys(now.toSpliced(151, 0, 'c')))).toBe(303);
  expect(kept(keys(now.with(10, 'x')))).toBeGreaterThan(303 - 80);
  // A change that takes one line more of those below it. With one of those above it, it begins
  // somewhere else, and is another change.
  expect(kept(keys(now.with(153, 'x')))).toBe(302);
  expect(kept(keys(now.with(149, 'x')))).toBe(303 - 1 - 5);
});

test('the changes of a text have one key each', () => {
  const was = file(400);
  const now = was.map((line, n) => (n % 3 === 0 ? `${line}!` : line));
  const all = parts(text(was), text(now));
  expect(new Set(all.map(({ key }) => key)).size).toBe(all.length);
  const [hunk] = all as [Extract<Part, { kind: 'hunk' }>];
  expect(hunk.hunk satisfies Hunk).toEqual({ was: [0, 1], now: [0, 1] });
});

test('thousands of small changes are laid out some hundred lines at a time, and stay where they are', () => {
  const was = file(4000);
  const now = was.map((line, n) => (n % 7 === 0 ? `${line}!` : line));
  const all = (next: readonly string[]) => {
    const own = parts(text(was), text(next));
    return { own, groups: groupsOf(own) };
  };
  const { own, groups } = all(now);
  expect(own.length).toBeGreaterThan(1000);
  expect(groups.length).toBeLessThan(30);
  expect(groups.flatMap((group) => group.parts)).toEqual([...own]);
  // As many lines as there are on the page: 4,000, and one more for each change.
  expect(groups.reduce((sum, { lines }) => sum + lines, 0)).toBe(4000 + Math.ceil(4000 / 7));
  // Where one is depends on the text before alone: nothing is made anew for a line that came above.
  const keys = (of: typeof groups) =>
    of.map(({ key, parts: each }) => [key, each.filter(({ kind }) => kind === 'hunk').length]);
  const next = all(['first', ...now]).groups;
  expect(keys(next).slice(1)).toEqual(keys(groups).slice(1));
});

test('the colours of a line are cut where other words begin and end, and no letter is lost', () => {
  const line = [
    ['keyword', 'const'],
    [undefined, ' tax = '],
    ['number', '19'],
    [undefined, ';'],
  ] as const;
  expect(wordsIn(line, [])).toEqual([{ isOther: false, pieces: line }]);
  expect(
    wordsIn(line, [
      [3, 9],
      [12, 14],
    ]),
  ).toEqual([
    { isOther: false, pieces: [['keyword', 'con']] },
    // One mark, whatever colours are in it.
    {
      isOther: true,
      pieces: [
        ['keyword', 'st'],
        [undefined, ' tax'],
      ],
    },
    { isOther: false, pieces: [[undefined, ' = ']] },
    { isOther: true, pieces: [['number', '19']] },
    { isOther: false, pieces: [[undefined, ';']] },
  ]);
  expect(wordsIn([], [[0, 1]])).toEqual([]);
});
