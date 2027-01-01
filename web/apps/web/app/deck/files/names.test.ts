import { expect, mock, test } from 'bun:test';
import { kindOf } from './kinds';
import { lookOf } from './look/looks';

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

test('once files came or went the names are asked for again, and the old ones stay until then', async () => {
  const answers: ((names: readonly string[]) => void)[] = [];
  const call = () =>
    new Promise((done) => {
      answers.push((names) => done({ names, more: false }));
    });
  const { names, dispose } = createRoot((end) => ({
    names: createNames(
      { call } as unknown as Parameters<typeof createNames>[0],
      'again',
      () => '/w',
    ),
    dispose: end,
  }));
  const answer = async (...known: readonly string[]): Promise<readonly string[] | undefined> => {
    answers.at(-1)?.(known);
    await Bun.sleep(0);
    flush();
    return names.index()?.names;
  };
  names.read();
  expect(await answer('a.ts')).toEqual(['a.ts']);
  names.read();
  expect(answers).toHaveLength(1);
  names.forget();
  names.read();
  expect(answers).toHaveLength(2);
  expect(names.index()?.names).toEqual(['a.ts']);
  // A file came while these were on their way: they may be without it.
  names.forget();
  names.read();
  expect(answers).toHaveLength(2);
  expect(await answer('a.ts', 'b.ts')).toEqual(['a.ts', 'b.ts']);
  names.read();
  expect(answers).toHaveLength(3);
  expect(await answer('a.ts', 'b.ts', 'c.ts')).toEqual(['a.ts', 'b.ts', 'c.ts']);
  names.read();
  expect(answers).toHaveLength(3);
  dispose();
});

test('names that were refused say why, and the next one who looks asks again', async () => {
  let isDown = true;
  let asked = 0;
  const call = async () => {
    asked += 1;
    if (isDown) throw new Error('nobody there');
    return { names: ['a.ts'], more: false };
  };
  const { names, dispose } = createRoot((end) => ({
    names: createNames(
      { call } as unknown as Parameters<typeof createNames>[0],
      'down',
      () => '/w',
    ),
    dispose: end,
  }));
  const read = async (): Promise<void> => {
    names.read();
    await Bun.sleep(0);
    flush();
  };
  expect(names.why()).toBeUndefined();
  await read();
  expect([names.index(), names.why() === undefined]).toEqual([undefined, false]);
  isDown = false;
  await read();
  expect([names.index()?.names, names.why(), asked]).toEqual([['a.ts'], undefined, 2]);
  dispose();
});

test('a file that is looked at has a sign in the tree that tells what it is', () => {
  const plain = kindOf('unknown');
  // One of each kind a viewer draws, and those that are its like.
  const like = [
    'a.csv a.tsv a.xlsx a.xlsm a.ods a.parquet',
    'a.db a.db3 a.sqlite a.sqlite3',
    'a.zip a.jar a.war a.whl a.vsix a.tar a.tgz a.gz',
    'a.ttf a.otf a.woff a.woff2',
    'a.png',
    'a.pdf',
    'a.docx',
    'a.glb',
    'a.mp4',
    'a.mp3',
  ].map((names) => names.split(' '));
  const signs = like.map((names) => {
    expect(names.map((name) => lookOf(name)?.name)).toEqual(
      names.map(() => lookOf(names[0] ?? '')?.name),
    );
    const [first = plain, ...others] = names.map(kindOf);
    for (const other of others) expect(other.sign).toBe(first.sign);
    return first.sign;
  });
  expect(signs).not.toContain(plain.sign);
  expect(new Set(signs).size).toBe(like.length);
  // A notebook is one to read, and its source has the colours of what it is written in.
  expect(kindOf('a.ipynb').language).toBe('json');
  expect(kindOf('a.ipynb').sign).toBe(kindOf('README').sign);
});
