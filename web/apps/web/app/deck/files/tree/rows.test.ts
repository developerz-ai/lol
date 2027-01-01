import { expect, test } from 'bun:test';
import type { ChangedFile } from '@web/protocol';
import { marksOf } from '../marks';
import type { Folder } from './folders';
import { createTyping, folderOf, type Press, treeKey } from './keys';
import {
  type FieldAt,
  groupsOf,
  type Item,
  isItem,
  keyOf,
  shownIn,
  type TreeOf,
  type TreeRow,
} from './rows';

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

test('each folder has a row of its own, also where it is all there is in another one', () => {
  expect(drawn([])).toEqual(['> deep', '> src', 'a.ts', 'b.ts']);
  // Of one that is closed nobody has to know what is in it.
  expect(treeOf([]).dirs).toEqual(['/w']);
  const open = treeOf(['/w/deep', '/w/deep/down']);
  expect(open.rows.map(say).slice(0, 4)).toEqual(['v deep', '  v down', '    > here', '> src']);
  expect(open.dirs).toEqual(['/w', '/w/deep', '/w/deep/down']);
});

test('where a folder is all there is in another one that is said, so that both open at once', () => {
  const open = ['/w/deep', '/w/deep/down', '/w/src'];
  expect([...treeOf(open).alone]).toEqual([
    ['/w/deep', '/w/deep/down'],
    ['/w/deep/down', '/w/deep/down/here'],
  ]);
  // What is gone from it still stands in it, and so does what is about to be made there.
  const { alone } = treeOf(open, {
    changed: [['/w/deep/old.ts', 'gone']],
    field: { dir: '/w/deep/down' },
  });
  expect([...alone]).toEqual([]);
  const list = {
    dir: '/w/src',
    more: true,
    entries: [{ name: 'z', kind: 'dir', size: 1 }],
  } as const;
  expect(treeOf(['/w/src'], { folders: { '/w/src': { list } } }).alone.size).toBe(0);
});

test('a name is typed in the row that gets it, a new one on top of its folder', () => {
  const open = ['/w/deep', '/w/deep/down'];
  const field = { dir: '/w/deep/down', path: '/w/deep/down/here' };
  expect(drawn(open, { field }).slice(0, 3)).toEqual(['v deep', '  v down', '    [field]']);
  expect(drawn(open, { field: { dir: '/w/deep' } }).slice(0, 3)).toEqual([
    ...['v deep', '  [field]', '  v down'],
  ]);
});

test('a folder that is gone has what git knows of it, and nobody asks the server', () => {
  const all = treeOf(['/w/lost'], {
    changed: [
      ['/w/lost/in/a.ts', 'gone'],
      ['/w/lost/b.ts', 'gone'],
    ],
  });
  expect(all.rows.map(say).slice(1, 4)).toEqual(['v lost gone', '  > in gone', '  b.ts gone']);
  expect([all.dirs, all.gone]).toEqual([['/w'], ['/w/lost']]);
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
    '> deep',
    '> src',
    '[field]',
    'b.ts',
  ]);
});

const press = (key: string, more: Partial<Press> = {}): Press => ({
  ...{ key, altKey: false, ctrlKey: false, metaKey: false, shiftKey: false },
  ...more,
});

test('a row that is as it was is the same one, whatever git says once more', () => {
  const file = { path: '/w/src/one.ts', name: 'src/one.ts', state: 'changed' } as const;
  const tree = (added: number): TreeOf => ({
    ...{ dir: '/w', unfolded: new Set(['/w/src']) },
    // All of it anew with each answer, as it comes over the wire.
    marks: marksOf([{ ...file }]),
    files: new Map([[file.path, { ...file, added }]]),
    folder: (dir) => ({
      list: {
        ...{ dir, more: false },
        entries: (FILES[dir] ?? []).map((name) => ({
          name: name.replace('/', ''),
          kind: name.endsWith('/') ? ('dir' as const) : ('file' as const),
          size: 1,
        })),
      },
    }),
  });
  const first = shownIn(tree(1));
  const again = shownIn(tree(1), first);
  expect(again.rows.every((row, at) => row === first.rows[at])).toBe(true);
  const next = shownIn(tree(2), again);
  const others = next.rows.filter((row, at) => row !== again.rows[at]);
  expect(others.map(say)).toEqual(['  one.ts']);
});

test('thousands of rows are laid out a hundred at a time, and a folder that opens moves few', () => {
  const many = Array.from({ length: 2000 }, (_, n) => `f${String(n).padStart(4, '0')}.ts`);
  const files = { '/w': ['a/', 'b/', 'c/'], '/w/a': many, '/w/b': many, '/w/c': ['x.ts'] };
  const one = groupsOf(treeOf(['/w/a'], { files }).rows);
  expect(one.flatMap(({ rows }) => rows).map(keyOf)).toEqual(
    treeOf(['/w/a'], { files }).rows.map(keyOf),
  );
  expect(Math.max(...one.map(({ rows }) => rows.length))).toBe(100);
  const two = groupsOf(treeOf(['/w/a', '/w/b'], { files }).rows);
  const keys = (groups: typeof one) => groups.map(({ key }) => key);
  expect(new Set(keys(two)).size).toBe(two.length);
  // Those of the first are what they were, and so is the row that was pressed.
  expect(keys(two).slice(0, one.length)).toEqual(keys(one));
  expect(two[one.length - 1]?.rows.map(keyOf)).toEqual(['dir /w/b']);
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
  expect([after('b.ts', 'ArrowDown'), after('deep', 'ArrowUp')]).toEqual([undefined, undefined]);
  expect([after('src', 'Home'), after('src', 'End')]).toEqual(['deep', 'b.ts']);
  expect([after('src', 'PageDown'), after('a.ts', 'PageUp')]).toEqual(['b.ts', 'deep']);
  expect([after('deep', 'ArrowRight'), after('src', 'ArrowRight')]).toEqual(['unfold', 'one.ts']);
  expect([
    after('src', 'ArrowLeft'),
    after('one.ts', 'ArrowLeft'),
    after('a.ts', 'ArrowLeft'),
  ]).toEqual(['fold', 'src', undefined]);
  expect(after('a.ts', 'ArrowRight')).toBeUndefined();
  expect([after('src', 'Enter'), after('deep', ' '), after('a.ts', 'Enter')]).toEqual([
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
