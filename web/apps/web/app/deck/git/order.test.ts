import { expect, test } from 'bun:test';
import type { ChangedFile } from '@web/protocol';
import { inOrder } from './order';

const file = (name: string, rest: Partial<ChangedFile> = {}): ChangedFile => ({
  path: `/w/${name}`,
  name,
  state: 'changed',
  ...rest,
});

test('what a person has to settle is first, then folder by folder, as a person counts', () => {
  const told = [
    file('src/b.ts'),
    file('src/part-10.ts'),
    file('src/part-2.ts', { state: 'new' }),
    file('README.md', { state: 'gone' }),
    file('src/z.ts', { isConflict: true }),
    file('src/a.ts'),
  ];
  expect(inOrder(told).map(({ name }) => name)).toEqual([
    'src/z.ts',
    'README.md',
    'src/a.ts',
    'src/b.ts',
    'src/part-2.ts',
    'src/part-10.ts',
  ]);
  // What the relay said stays as it is: others read it too.
  expect(told[0]?.name).toBe('src/b.ts');
});
