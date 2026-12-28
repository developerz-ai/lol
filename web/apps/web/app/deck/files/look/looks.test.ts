// Which files are looked at, and that what the deck itself loads for it stays as small as it is.
import { expect, test } from '@ultimat3/testing';
import { lookOf } from './looks';
import { VIEWERS } from './viewers';

test('a file is looked at by its ending, in any case, and one without an ending is text', () => {
  const kinds = {
    'a.PNG': 'image',
    'a.b.jpeg': 'image',
    'logo.svg': 'drawing',
    'paper.pdf': 'pdf',
    'letter.docx': 'word',
    'old.doc': 'word',
    'ring.gltf': 'model',
    'clip.MOV': 'film',
    'song.flac': 'sound',
    'main.ts': undefined,
    Makefile: undefined,
    png: 'image',
    'a.': undefined,
  };
  for (const [file, name] of Object.entries(kinds))
    expect([file, lookOf(file)?.name]).toEqual([file, name]);
});

test('what is text as well can be read as text', () => {
  const texts = ['a.svg', 'a.gltf', 'a.obj', 'a.png', 'a.pdf', 'a.glb'].map(
    (file) => lookOf(file)?.isText,
  );
  expect(texts).toEqual([true, true, true, false, false, false]);
});

test('each kind has something that draws it, and it is there when it is asked for', async () => {
  for (const load of Object.values(VIEWERS)) expect(typeof (await load())).toBe('function');
});

test('the deck names no viewer: they are found on a page of their own', async () => {
  const transpiler = new Bun.Transpiler({ loader: 'tsx' });
  const named = await Promise.all(
    ['contract.ts', 'looks.ts', 'load.ts', 'ways.tsx', 'file-pane.tsx'].map(async (file) =>
      transpiler.scanImports(await Bun.file(`${import.meta.dir}/${file}`).text()),
    ),
  );
  const mine = named.flat().flatMap(({ path }) => (path.startsWith('./') ? [path] : []));
  expect(new Set(mine)).toEqual(new Set(['./load', './looks', './ways']));
});
