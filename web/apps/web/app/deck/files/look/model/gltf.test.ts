import { expect, test } from '@ultimat3/testing';
import type { LookProps } from '../contract';
import { toldIn } from '../errors';
import { Lane } from '../lane';
import { Source } from '../source';
import { aSource } from '../testing/file';
import { aPage } from '../testing/page';
import { loadBeside, ownOnly } from './gltf';

test('pictures beside it are there under their names, and one that is gone is left out', async () => {
  using page = aPage();
  const { source, asked } = aSource('/m/a.gltf', {
    '/m/a.gltf': '{}',
    '/m/tex/100% wood.png': 'wood',
    '/m/50%.png': 'half',
    '/m/tex/oak.png': 'oak',
  });
  const images = [
    { uri: 'tex/100%25%20wood.png' },
    { uri: 'tex/100%25%20wood.png' },
    { uri: '50%.png' },
    { uri: 'tex\\oak.png' },
    { uri: 'gone.png' },
    { uri: 'https://example.com/a.png' },
    { uri: '//example.com/a.png' },
    { uri: '/etc/passwd' },
    { uri: 'data:image/png;base64,d29vZA==' },
    { uri: 'data:application/octet-stream,a%20b' },
    { uri: 'data:image/svg+xml,x' },
    { uri: 'data:,,,%4\t1' },
    {},
  ];
  const beside = await loadBeside({ images }, source);
  // three.js reads the file once more, and is given these in place of the addresses in it.
  const again = structuredClone(images);
  beside.into({ images: again });
  expect(again.at(-1)).toEqual({});
  const at = (uri: string): string =>
    again[images.findIndex((one) => one.uri === uri)]?.uri ?? 'none';
  expect(again[1]).toEqual({ uri: at('tex/100%25%20wood.png') });
  const names = ['tex/100%25%20wood.png', '50%.png', 'tex\\oak.png'];
  const texts = names.map((uri) => page.urls.get(at(uri))?.text());
  expect(await Promise.all(texts)).toEqual(['wood', 'half', 'oak']);
  // Its own data: no page may ask an address for it that holds it, so it gets another one.
  const own = [
    ...['image/png;base64,d29vZA==', 'application/octet-stream,a%20b', 'image/svg+xml,x'],
    ',,,%4\t1',
  ];
  const blobs = own.map((uri) => page.urls.get(at(`data:${uri}`)));
  expect(blobs.map((blob) => blob?.type)).toEqual(['image/png', '', '', '']);
  expect(await Promise.all(blobs.map((blob) => blob?.text()))).toEqual(['wood', 'a b', 'x', ',,A']);
  for (const uri of ['gone.png', 'https://example.com/a.png', '/etc/passwd']) {
    expect(at(uri)).toBe('blob:nothing');
  }
  expect(asked.map(({ path }) => path)).toEqual([
    '/m/tex/100% wood.png',
    '/m/50%.png',
    '/m/tex/oak.png',
    '/m/gone.png',
  ]);
  beside[Symbol.dispose]();
  expect(page.urls.size).toBe(0);
  await expect(loadBeside({ buffers: [{ uri: 'data:;base64,%' }] }, source)).rejects.toThrow();
  expect(page.urls.size).toBe(0);
});

test('one that names more files than a page can load is refused, and nothing of it is loaded', async () => {
  using page = aPage();
  const { source, asked } = aSource('/m/a.gltf', { '/m/a.gltf': '{}', '/m/a.bin': 'a' });
  const buffers = Array.from({ length: 2000 }, (_, at) => ({ uri: `data:,${at}` }));
  const file = structuredClone({ buffers, images: [{}] });
  const beside = await loadBeside(file, source);
  beside.into(file);
  // Each of them, and the last one too.
  expect(await page.urls.get(file.buffers.at(-1)?.uri ?? '')?.text()).toBe('1999');
  beside[Symbol.dispose]();
  for (const uri of ['data:,x', 'a.bin']) {
    const over = { buffers, images: [{ uri }] };
    const thrown = await loadBeside(over, source).catch((error: unknown) => error);
    expect(toldIn(thrown).reason).toBe('tooLong');
  }
  expect([page.urls.size, asked]).toEqual([0, []]);
});

test('what is named again and again is one file, in place or beside it', async () => {
  using page = aPage();
  const { source, asked } = aSource('/m/a.gltf', { '/m/a.gltf': '{}', '/m/a.png': 'a' });
  const own = 'data:image/png;base64,d29vZA==';
  const once = [{ uri: 'a.png' }, { uri: own }, { uri: 'gone.png' }];
  (await loadBeside({ images: once }, source))[Symbol.dispose]();
  const paths = asked.splice(0).map(({ path }) => path);
  const images = Array.from({ length: 6000 }, (_, at) => ({ uri: once[at % 3]?.uri ?? '' }));
  const file = structuredClone({ images });
  const beside = await loadBeside({ images }, source);
  beside.into(file);
  expect(page.urls.size).toBe(2);
  expect(new Set(file.images.map(({ uri }) => uri))).toEqual(
    new Set([...page.urls.keys(), 'blob:nothing']),
  );
  // As often as for one of each.
  expect(asked.map(({ path }) => path)).toEqual(paths);
  beside[Symbol.dispose]();
  expect(page.urls.size).toBe(0);
});

test('no other address is asked for a model, whatever is in it', () => {
  const own = 'blob:https://example.com/1';
  expect([own, 'https://example.com/a.png', '/etc/passwd', 'data:,x'].map(ownOnly)).toEqual([
    own,
    ...Array.from({ length: 3 }, () => 'blob:nothing'),
  ]);
});

test('what is beside it is counted together, and nothing is loaded past the bound', async () => {
  using page = aPage();
  const part = 60 * 1024 * 1024;
  const asked: string[] = [];
  const read: LookProps['read'] = async (path, { at, length }) => {
    asked.push(path);
    const bytes = Buffer.alloc(Math.min(length, part - at)).toString('base64');
    return { bytes, size: part, stamp: '1' };
  };
  const source = new Source('/m/a.gltf', {
    read,
    signal: new AbortController().signal,
    lane: new Lane(() => 0),
  });
  const buffers = Array.from({ length: 20 }, (_, at) => ({ uri: `${at}.bin` }));
  const thrown = await loadBeside({ buffers }, source).catch((error: unknown) => error);
  expect(toldIn(thrown)).toEqual({ reason: 'tooBig', vars: { most: '256 MB' } });
  expect(new Set(asked).size).toBe(5);
  expect(page.urls.size).toBe(0);
});
