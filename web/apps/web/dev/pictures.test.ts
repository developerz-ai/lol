// The committed pictures are those of the drawing as it is now, and each is what its use asks for.
import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { probeImage } from '@ultimat3/core';
import { card, hashOf, ico, icons, MASKED, stamped, tabs, vectors } from './pictures';

const AGAIN = 'bun apps/web/dev/pictures.ts';
const FAVICON = join(import.meta.dir, '../site/favicon.ico');

describe(`drawn again by: ${AGAIN}`, () => {
  test('the vectors are the drawing', async () => {
    for (const { file, text } of vectors()) expect(await Bun.file(file).text()).toBe(text);
  });

  test('every PNG carries the hash of what it was drawn from, and has its size', async () => {
    for (const { file, html, width, height } of [...icons(), await card()]) {
      const png = await Bun.file(file).bytes();
      expect(Buffer.from(png).includes(`tEXtSource\0${hashOf(html)}`)).toBe(true);
      expect(probeImage(png)).toMatchObject({ width, height });
      // Some chats skip the picture of a link that is bigger.
      expect(png.length).toBeLessThan(300_000);
    }
  });

  test('the tab has all its sizes in one file', async () => {
    const file = Buffer.from(await Bun.file(FAVICON).bytes());
    expect([...file.subarray(0, 6)]).toEqual([0, 0, 1, 0, 3, 0]);
    for (const [index, { html, width }] of tabs().entries()) {
      const entry = 6 + 16 * index;
      const from = file.readUInt32LE(entry + 12);
      const png = file.subarray(from, from + file.readUInt32LE(entry + 8));
      expect(file[entry]).toBe(width);
      expect(probeImage(new Uint8Array(png)).width).toBe(width);
      expect(png.includes(hashOf(html))).toBe(true);
    }
  });
});

test('the roundest mask of Android cuts nothing off', () => {
  // The farthest corner of the mark from the middle of the tile, in its steps of 16 a side.
  expect(Math.hypot(7, 5.5) * MASKED).toBeLessThan(16 * 0.4);
});

test('a stamped picture and one inside an .ico are still pictures', async () => {
  const [first] = icons();
  const png = await Bun.file(first?.file ?? '').bytes();
  const twice = stamped(png, 'x');
  expect(probeImage(twice)).toMatchObject({ width: 1024, height: 1024 });
  const file = Buffer.from(ico([{ size: 256, png: twice }]));
  // A byte has no 256: the format says 0 for it.
  expect(file[6]).toBe(0);
  expect(file.subarray(22).equals(Buffer.from(twice))).toBe(true);
});
