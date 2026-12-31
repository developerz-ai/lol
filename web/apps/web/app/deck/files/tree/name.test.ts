import { expect, test } from 'bun:test';
import { faultOf, stemOf, targetOf } from './name';

test('a name with slashes leads into folders, and two dots lead out of them', () => {
  expect(targetOf('/w/src', 'a.ts')).toBe('/w/src/a.ts');
  expect(targetOf('/w/src', ' a/b/c.ts ')).toBe('/w/src/a/b/c.ts');
  expect(targetOf('/w/src', '../docs/a.md')).toBe('/w/docs/a.md');
  expect(targetOf('/', 'a')).toBe('/a');
  const bad = [
    '',
    '/a',
    'a/',
    'a//b',
    '.',
    './a',
    '..',
    'a/..',
    'a\u0000',
    'a\u202e',
    'x'.repeat(256),
  ];
  for (const typed of bad) expect([typed, targetOf('/w', typed)]).toEqual([typed, undefined]);
  // By its bytes, as the file system counts them.
  expect([targetOf('/w', 'ü'.repeat(127)), targetOf('/w', 'ü'.repeat(128))]).toEqual([
    `/w/${'ü'.repeat(127)}`,
    undefined,
  ]);
});

test('what is known to be there is said while somebody types', () => {
  const known: Readonly<Record<string, readonly (readonly [string, 'dir' | 'file'])[]>> = {
    '/w': [
      ['src', 'dir'],
      ['a.ts', 'file'],
    ],
    '/w/src': [['b.ts', 'file']],
  };
  const list = (dir: string) => {
    const entries = known[dir]?.map(([name, kind]) => ({ name, kind, size: 1 }));
    return entries === undefined ? undefined : { dir, entries, more: false };
  };
  const fault = (typed: string, was?: string) => faultOf({ dir: '/w', typed, was, list });
  expect(['', '  ', 'c.ts', 'src/c.ts', 'new/c.ts'].map((each) => fault(each))).toEqual(
    Array(5).fill(undefined),
  );
  expect([fault('a.ts'), fault('src'), fault('src/b.ts'), fault('a.ts/b')]).toEqual(
    Array(4).fill('taken'),
  );
  expect(fault('a/')).toBe('bad');
  // It may keep its own name, and no folder goes into itself.
  expect([fault('a.ts', '/w/a.ts'), fault('src/in', '/w/src'), fault('b.ts', '/w/a.ts')]).toEqual([
    undefined,
    'inside',
    undefined,
  ]);
});

test('on top of all folders the way up has an end', () => {
  const list = (dir: string) => ({
    ...{ dir, more: false },
    entries: [{ name: 'etc', kind: 'file', size: 1 } as const],
  });
  const fault = (typed: string) => faultOf({ dir: '/', typed, list });
  expect([fault('new.ts'), fault('a/new.ts'), fault('etc/new.ts')]).toEqual([
    undefined,
    undefined,
    'taken',
  ]);
});

test('what is typed over is the name without its ending', () => {
  expect([
    stemOf('page.test.ts', 'file'),
    stemOf('.env', 'file'),
    stemOf('Makefile', 'file'),
    stemOf('v1.2', 'dir'),
  ]).toEqual([9, 4, 8, 4]);
});
