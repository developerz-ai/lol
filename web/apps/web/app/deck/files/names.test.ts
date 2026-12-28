import { expect, mock, test } from 'bun:test';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createRoot, createSignal, flush } = await import('solid-js');
const { createNames } = await import('./names');

test('names that made room for those of other folders are read again, others once a window', async () => {
  const asked: string[] = [];
  const call = async (_box: string, _verb: string, { dir }: { dir: string }) => {
    asked.push(dir);
    return { names: [`${dir}.ts`], more: false };
  };
  const [dir, setDir] = createSignal('a', { ownedWrite: true });
  const { names, dispose } = createRoot((end) => ({
    names: createNames({ call } as unknown as Parameters<typeof createNames>[0], 'box', dir),
    dispose: end,
  }));
  const readIn = async (folder: string): Promise<readonly string[] | undefined> => {
    setDir(folder);
    flush();
    names.read();
    names.read();
    await Bun.sleep(0);
    flush();
    return names.index()?.names;
  };
  for (const folder of ['a', 'b', 'c', 'd']) expect(await readIn(folder)).toEqual([`${folder}.ts`]);
  expect(await readIn('d')).toEqual(['d.ts']);
  expect(asked).toEqual(['a', 'b', 'c', 'd']);
  expect(await readIn('a')).toEqual(['a.ts']);
  expect(asked).toEqual(['a', 'b', 'c', 'd', 'a']);
  dispose();
});
