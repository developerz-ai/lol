import { expect, test } from '@ultimat3/testing';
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
});
