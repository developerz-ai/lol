import { expect, test } from 'bun:test';
import type { ChangedFile } from '@web/protocol';
import { apart, marksOf, rowsOf, stirred } from './marks';

const file = (name: string, state: ChangedFile['state'] = 'changed'): ChangedFile => ({
  path: `/w/${name}`,
  name,
  state,
});
const listOf = (names: readonly string[], more = false) => ({
  entries: names.map((name) => ({ name, kind: 'file', size: 1 }) as const),
  more,
});

test('git and a list are apart by what is gone and still in it, or there and not in it yet', () => {
  const marks = marksOf([file('a/old.ts', 'gone'), file('a/new.ts', 'new'), file('b/c.ts')]);
  expect(apart('/w/a', listOf(['old.ts']), marks)).toEqual(['old.ts', 'new.ts']);
  expect(apart('/w/a', listOf(['new.ts']), marks)).toEqual([]);
  // A list that is cut short leaves out what is there.
  expect(apart('/w/a', listOf(['old.ts'], true), marks)).toEqual(['old.ts']);
  expect(apart('/w', listOf(['a']), marks)).toEqual(['b']);
  expect(apart('/w/none', listOf([]), marks)).toEqual([]);
  // A folder of which all is gone is gone.
  expect(apart('/w', listOf(['a']), marksOf([file('a/x', 'gone')]))).toEqual(['a']);
});

test('a folder has one order, also when something that is gone is among its files', () => {
  const entries = ['Dockerfile', 'README.md', 'a10', 'a9', 'package.json'].map(
    (name) => ({ name, kind: 'file', size: 1 }) as const,
  );
  const names = (files: readonly ChangedFile[]) =>
    rowsOf('/w', { entries, more: false }, marksOf(files)).map(({ name }) => name);
  const order = ['a9', 'a10', 'Dockerfile', 'package.json', 'README.md'];
  expect(names([])).toEqual(order);
  expect(names([file('b', 'gone')])).toEqual(order.toSpliced(2, 0, 'b'));
});

test('names move in the folders of what came, went or was committed, not of what was written again', () => {
  const was = [file('a/1.ts'), file('b/2.ts', 'new')];
  const again = [{ ...file('a/1.ts'), at: 5, added: 3 }, file('b/2.ts', 'new')];
  expect([...stirred(was, again)]).toEqual([]);
  expect([...stirred(was, [file('a/1.ts')])]).toEqual(['/w/b', '/w', '/']);
  expect(stirred(was, [...was, file('a/x/3.ts', 'new')]).has('/w/a')).toBe(true);
  expect(stirred([file('a/1.ts', 'gone')], [file('a/1.ts')]).has('/w/a')).toBe(true);
});
