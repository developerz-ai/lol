import { expect, test } from 'bun:test';
import type { ChangedFile } from '@web/protocol';
import { marksOf } from '../marks';
import type { Folder } from './folders';
import { createTyping, folderOf, type Press, treeKey } from './keys';
import { type FieldAt, type Item, isItem, keyOf, shownIn, type TreeRow } from './rows';

/** `a/` is a folder. */
type Files = Readonly<Record<string, readonly string[]>>;

const FILES: Files = {
  '/w': ['deep/', 'src/', 'a.ts', 'b.ts'],
  '/w/deep': ['down/'],
  '/w/deep/down': ['here/'],
  '/w/deep/down/here': ['x.ts', 'y.ts'],
  '/w/src': ['one.ts'],
};

const treeOf = (
  open: readonly string[],
  {
    files = FILES,
    changed = [],
    field,
    folders = {},
  }: {
    readonly files?: Files;
    readonly changed?: readonly (readonly [string, ChangedFile['state']])[];
    readonly field?: FieldAt;
    readonly folders?: Readonly<Record<string, Folder>>;
  } = {},
) =>
  shownIn({
    dir: '/w',
    unfolded: new Set(open),
    marks: marksOf(changed.map(([path, state]) => ({ path, name: path, state }))),
    field,
    folder: (dir) =>
      folders[dir] ??
      (files[dir] === undefined
        ? {}
        : {
            list: {
              dir,
              more: false,
              entries: files[dir].map((name) => ({
                name: name.replace('/', ''),
                kind: name.endsWith('/') ? ('dir' as const) : ('file' as const),
                size: 1,
              })),
            },
          }),
  });

const say = (row: TreeRow): string => {
  const words = isItem(row)
    ? `${row.kind === 'dir' ? (row.isOpen ? 'v ' : '> ') : ''}${row.name}${row.isGone ? ' gone' : ''}`
    : row.kind === 'note'
      ? `(${row.says})`
      : `[${row.kind}]`;
  return '  '.repeat(row.level) + words;
};
const drawn = (...given: Parameters<typeof treeOf>) => treeOf(...given).rows.map(say);

test('a chain of folders that hold nothing else is one row, and opens as one', () => {
  expect(drawn([])).toEqual(['> deep/down/here', '> src', 'a.ts', 'b.ts']);
  // Folded it is named by what is in them, so that they are read again as well.
  expect(treeOf([]).dirs).toEqual(['/w', '/w/deep', '/w/deep/down']);
  const open = treeOf(['/w/deep']);
  expect(open.rows.map(say)).toEqual([
    'v deep/down/here',
    '  x.ts',
    '  y.ts',
    '> src',
    'a.ts',
    'b.ts',
  ]);
  expect(open.dirs).toEqual(['/w', '/w/deep', '/w/deep/down', '/w/deep/down/here']);
  // While nobody knows what is in it, it is one folder; the row stays the same one.
  const files = { ...FILES, '/w/deep/down': undefined } as unknown as Files;
  const early = treeOf(['/w/deep'], { files });
  expect(early.rows.map(say)[0]).toBe('v deep/down');
  expect(early.dirs.at(-1)).toBe('/w/deep/down');
  expect(keyOf(early.rows[0] as Item)).toBe(keyOf(open.rows[0] as Item));
  // What is gone from it still stands in it, so it is no chain.
  expect(drawn([], { changed: [['/w/deep/old.ts', 'gone']] })[0]).toBe('> deep');
});

test('the last folder of a chain gets another name in the place of the chain', () => {
  const field = { dir: '/w/deep/down', path: '/w/deep/down/here' };
  expect(drawn([], { field })).toEqual(['[field]', '> src', 'a.ts', 'b.ts']);
  expect(drawn(['/w/deep'], { field })[0]).toBe('[field]');
  // A new one stands beside the only one, so it is no chain any more.
  expect(
    drawn(['/w/deep', '/w/deep/down'], { field: { dir: '/w/deep/down' } }).slice(0, 3),
  ).toEqual(['v deep/down', '  [field]', '  > here']);
});

test('a link that leads back up makes no row without an end', () => {
  const files = new Proxy({} as Files, { get: () => ['a/'] });
  expect(drawn([], { files })).toEqual([`> ${Array(21).fill('a').join('/')}`]);
});

test('a folder that is gone has what git knows of it, and nobody asks the server', () => {
  const all = treeOf(['/w/lost'], {
    changed: [
      ['/w/lost/in/a.ts', 'gone'],
      ['/w/lost/b.ts', 'gone'],
    ],
  });
  expect(all.rows.map(say).slice(1, 4)).toEqual(['v lost gone', '  > in gone', '  b.ts gone']);
  expect([all.dirs, all.gone]).toEqual([['/w', '/w/deep', '/w/deep/down'], ['/w/lost']]);
  const [, lost] = all.rows;
  expect(lost).toMatchObject({ at: 2, of: 5, mark: { inside: 2 } });
});

test('an empty folder says so, one that is too long as well, and a refusal stands in its folder', () => {
  const files = { ...FILES, '/w/src': [] };
  expect(drawn(['/w/src'], { files })[2]).toBe('  (empty)');
  const list = {
    dir: '/w/src',
    more: true,
    entries: [{ name: 'z', kind: 'file', size: 1 }],
  } as const;
  expect(drawn(['/w/src'], { folders: { '/w/src': { list } } }).slice(2, 4)).toEqual([
    '  z',
    '  (more)',
  ]);
  const why = { code: 'offline', message: 'away' } as const;
  expect(drawn(['/w/src'], { folders: { '/w/src': { why } } })[2]).toBe('  [trouble]');
  // What it was before stays in sight.
  expect(drawn(['/w/src'], { folders: { '/w/src': { why, list } } }).slice(2, 4)).toEqual([
    '  [trouble]',
    '  z',
  ]);
});

test('the field for a name is on top of its folder, or in place of the row that gets another', () => {
  expect(drawn(['/w/src'], { field: { dir: '/w/src' } }).slice(1, 4)).toEqual([
    'v src',
    '  [field]',
    '  one.ts',
  ]);
  const files = { ...FILES, '/w/src': [] };
  expect(drawn(['/w/src'], { files, field: { dir: '/w/src' } })[3]).toBe('a.ts');
  expect(drawn([], { field: { dir: '/w', path: '/w/a.ts' } })).toEqual([
    '> deep/down/here',
    '> src',
    '[field]',
    'b.ts',
  ]);
  // A chain is taken apart where something is about to stand beside a part of it.
  expect(drawn(['/w/deep'], { field: { dir: '/w/deep' } }).slice(0, 3)).toEqual([
    'v deep',
    '  [field]',
    '  > down/here',
  ]);
});

const press = (key: string, more: Partial<Press> = {}): Press => ({
  ...{ key, altKey: false, ctrlKey: false, metaKey: false, shiftKey: false },
  ...more,
});

test('the arrows walk the rows, open a folder and go in, and lead back up', () => {
  const { rows } = treeOf(['/w/src']);
  const item = (name: string): Item => {
    const found = rows.find((row): row is Item => isItem(row) && row.name === name);
    if (found === undefined) expect.unreachable(name);
    return found;
  };
  const after = (name: string, key: string, more?: Partial<Press>): string | undefined => {
    const it = treeKey(rows, item(name), press(key, more));
    return it === undefined ? undefined : it.does === 'go' ? it.to.name : it.does;
  };
  expect(after('src', 'ArrowDown')).toBe('one.ts');
  expect(after('a.ts', 'ArrowUp')).toBe('one.ts');
  expect([after('b.ts', 'ArrowDown'), after('deep/down/here', 'ArrowUp')]).toEqual([
    undefined,
    undefined,
  ]);
  expect([after('src', 'Home'), after('src', 'End')]).toEqual(['deep/down/here', 'b.ts']);
  expect([after('src', 'PageDown'), after('a.ts', 'PageUp')]).toEqual(['b.ts', 'deep/down/here']);
  expect([after('deep/down/here', 'ArrowRight'), after('src', 'ArrowRight')]).toEqual([
    'unfold',
    'one.ts',
  ]);
  expect([
    after('src', 'ArrowLeft'),
    after('one.ts', 'ArrowLeft'),
    after('a.ts', 'ArrowLeft'),
  ]).toEqual(['fold', 'src', undefined]);
  expect(after('a.ts', 'ArrowRight')).toBeUndefined();
  expect([after('src', 'Enter'), after('deep/down/here', ' '), after('a.ts', 'Enter')]).toEqual([
    'fold',
    'unfold',
    'show',
  ]);
  expect([after('a.ts', 'F2'), after('a.ts', 'Delete')]).toEqual(['rename', 'delete']);
  expect(after('a.ts', 'c', { ctrlKey: true })).toBe('copy');
  expect(after('a.ts', 'C', { metaKey: true })).toBe('copy');
  // Those of the window and of the browser.
  expect(after('a.ts', 'f', { ctrlKey: true })).toBeUndefined();
  expect(after('a.ts', 'ArrowDown', { altKey: true })).toBeUndefined();
  expect(after('a.ts', 'F10', { shiftKey: true })).toBeUndefined();
  expect(after('a.ts', 'x')).toBeUndefined();
  expect(folderOf(rows, item('one.ts'))?.name).toBe('src');
});

test('an open folder with nothing in it leads the right arrow nowhere', () => {
  const { rows } = treeOf(['/w/src'], { files: { ...FILES, '/w/src': [] } });
  expect(treeKey(rows, rows[1] as Item, press('ArrowRight'))).toBeUndefined();
});

test('letters go to the name that begins with them, one again and again from name to name', () => {
  const files = { '/w': ['sample/', 'src/', 'story.ts', 'a b.ts', 'a.ts'] };
  const { rows } = treeOf([], { files });
  const type = createTyping();
  let on = rows[4] as Item;
  let now = 0;
  const typed = (word: string, pause = 100, more?: Partial<Press>): string | undefined => {
    let found: Item | undefined;
    for (const key of word) {
      now += pause;
      found = type(rows, on, press(key, more), now);
      on = found ?? on;
    }
    return found?.name;
  };
  expect(typed('s')).toBe('sample');
  expect(typed('s', 1000)).toBe('src');
  expect(typed('s')).toBe('story.ts');
  now += 1000;
  expect(typed('st')).toBe('story.ts');
  now += 1000;
  expect(typed('A b')).toBe('a b.ts');
  now += 1000;
  // Alone a blank is a press on the row, and what is held with Ctrl is no letter.
  expect([typed(' '), typed('s', 100, { ctrlKey: true }), typed('zz')]).toEqual([
    undefined,
    undefined,
    undefined,
  ]);
  expect(type(rows, on, press('Enter'), now)).toBeUndefined();
});
