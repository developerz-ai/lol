// The names in an archive as folders: hostile ones, two of one name, 10,000 levels.
import { expect, test } from '@ultimat3/testing';
import { type Folder, joined, rowsIn, shownName, top } from './folders';
import type { Item } from './held';

const item = (name: string): Item => ({ name, is: name.endsWith('/') ? 'folder' : 'file' });
type Tree = readonly (string | readonly [string, Tree])[];
/** All of it, as somebody sees it who opens every folder. */
const treeOf = (folder: Folder): Tree =>
  rowsIn(folder).map((row) => {
    if ('item' in row) return shownName(row.name);
    const { name, folder: inside } = joined(row);
    return [shownName(name), treeOf(inside)];
  });
const tree = (...names: readonly string[]): Tree => treeOf(top(names.map(item)));

test('names that lead out of it, or nowhere, are shown as they are', () => {
  expect(tree('../../etc/passwd', '/etc/passwd', 'a.txt')).toEqual([
    ['/etc', ['passwd']],
    ['../../etc', ['passwd']],
    'a.txt',
  ]);
  expect(tree('/a', '/b/c')).toEqual([['/', [['b', ['c']], 'a']]]);
  expect(tree('', '/', '.', './', '//')).toEqual([['/', []], '�', '�']);
  expect(tree('..')).toEqual(['..']);
  expect(tree('C:\\Windows\\a.txt')).toEqual(['C:\\Windows\\a.txt']);
  expect(tree('constructor', '__proto__/toString')).toEqual([
    ['__proto__', ['toString']],
    'constructor',
  ]);
});

test('nothing in a name is unseen, and a long one is cut in its middle', () => {
  expect(tree('a\0b\x1b[31m.txt', 'cod\u202eexe.txt', '\0')).toEqual([
    '�',
    'ab[31m.txt',
    'codexe.txt',
  ]);
  const long = shownName(`first${'x'.repeat(60_000)}last`);
  expect(long).toHaveLength(201);
  expect(long).toMatch(/^first.*…x+last$/);
});

test('one way to write a folder is as good as another', () => {
  expect(tree('./', './a//b/', './a/b/c.txt', 'a/./b/d.txt')).toEqual([
    ['a/b', ['c.txt', 'd.txt']],
  ]);
});

test('folders with nothing but one folder in them are one row, up to where there is more', () => {
  expect(
    tree('src/main/java/A.java', 'src/main/java/b/B.java', 'src/main/java/b/c/C.java'),
  ).toEqual([['src/main/java', [['b', [['c', ['C.java']], 'B.java']], 'A.java']]]);
  expect(tree('a/', 'a/b/', 'a/b/c/')).toEqual([['a/b/c', []]]);
  expect(tree('a/b/c.txt', 'a/d.txt')).toEqual([['a', [['b', ['c.txt']], 'd.txt']]]);
});

test('a name that is a folder and a file is both, and two files of one name are two', () => {
  expect(tree('a', 'a/b', 'a', 'a/b')).toEqual([['a', ['b', 'b']], 'a', 'a']);
  const [first, second]: readonly Item[] = [
    { name: 'a', is: 'file', size: 1 },
    { name: './a', is: 'file', size: 2 },
  ];
  if (!first || !second) expect.unreachable('two are there');
  expect(rowsIn(top([first, second])).map((row) => 'item' in row && row.item)).toEqual([
    first,
    second,
  ]);
});

test('numbers in names are sorted as numbers, letters without their size', () => {
  const names = [
    'b10',
    'B9',
    'a',
    'é',
    'f',
    'e',
    'b010',
    '10',
    '9',
    '_a',
    '2026-01-02',
    `b${'9'.repeat(30)}`,
  ];
  expect(tree(...names)).toEqual([
    '9',
    '10',
    '2026-01-02',
    '_a',
    'a',
    'B9',
    'b10',
    'b010',
    `b${'9'.repeat(30)}`,
    'e',
    'é',
    'f',
  ]);
});

test('10,000 levels are one row, or as many as somebody opens', () => {
  const deep = 'a/'.repeat(10_000);
  const [only, ...others] = rowsIn(top([item(`${deep}x`), item(`${deep}y`)]));
  if (only === undefined || !('folder' in only)) expect.unreachable('a folder is there');
  expect(others).toEqual([]);
  const { name, folder } = joined(only);
  expect(name).toBe(deep.slice(0, -1));
  expect(treeOf(folder)).toEqual(['x', 'y']);
  // One beside each of them.
  const steps = Array.from({ length: 2000 }, (_, at) => item(`${'a/'.repeat(at)}x`));
  let here = top(steps);
  let levels = 0;
  for (;;) {
    const [next] = rowsIn(here);
    if (next === undefined || !('folder' in next)) break;
    here = joined(next).folder;
    levels += 1;
  }
  expect(levels).toBe(1999);
});
