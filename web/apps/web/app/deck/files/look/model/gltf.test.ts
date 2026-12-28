import { expect, test } from '@ultimat3/testing';
import type { LookProps } from '../contract';
import { toldIn } from '../errors';
import { Lane } from '../lane';
import { Source } from '../source';
import { aSource } from '../testing/file';
import { aPage } from '../testing/page';
import { loadBeside } from './gltf';

test('pictures beside it are there under their names, and one that is gone is left out', async () => {
  using page = aPage();
  const { source, asked } = aSource('/m/a.gltf', {
    '/m/a.gltf': '{}',
    '/m/tex/100% wood.png': 'wood',
    '/m/50%.png': 'half',
  });
  const images = [
    { uri: 'tex/100%25%20wood.png' },
    { uri: 'tex/100%25%20wood.png' },
    { uri: '50%.png' },
    { uri: 'gone.png' },
    { uri: 'https://example.com/a.png' },
    { uri: '//example.com/a.png' },
    { uri: '/etc/passwd' },
    { uri: 'data:image/png;base64,d29vZA==' },
    { uri: 'data:application/octet-stream,a%20b' },
    { uri: 'data:image/svg+xml,x' },
    {},
  ];
  const beside = await loadBeside({ images }, source);
  const at = (uri: string) => beside.addressOf(uri);
  const texts = ['tex/100%25%20wood.png', '50%.png'].map((uri) => page.urls.get(at(uri))?.text());
  expect(await Promise.all(texts)).toEqual(['wood', 'half']);
  // Its own data: no page may ask an address for it that holds it, so it gets another one.
  const own = ['image/png;base64,d29vZA==', 'application/octet-stream,a%20b', 'image/svg+xml,x'];
  const blobs = own.map((uri) => page.urls.get(at(`data:${uri}`)));
  expect(blobs.map((blob) => blob?.type)).toEqual(['image/png', '', '']);
  expect(await Promise.all(blobs.map((blob) => blob?.text()))).toEqual(['wood', 'a b', 'x']);
  for (const uri of ['gone.png', 'https://example.com/a.png', '/etc/passwd']) {
    expect(at(uri)).toBe('blob:nothing');
  }
  expect(asked.map(({ path }) => path)).toEqual([
    '/m/tex/100% wood.png',
    '/m/50%.png',
    '/m/gone.png',
  ]);
  beside[Symbol.dispose]();
  expect(page.urls.size).toBe(0);
  await expect(loadBeside({ buffers: [{ uri: 'data:;base64,%' }] }, source)).rejects.toThrow();
  expect(page.urls.size).toBe(0);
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
    lane: new Lane(),
  });
  const buffers = Array.from({ length: 20 }, (_, at) => ({ uri: `${at}.bin` }));
  const thrown = await loadBeside({ buffers }, source).catch((error: unknown) => error);
  expect(toldIn(thrown)).toEqual({ reason: 'tooBig', vars: { most: '256 MB' } });
  expect(new Set(asked).size).toBe(5);
  expect(page.urls.size).toBe(0);
});
