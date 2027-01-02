import { expect, test } from 'bun:test';
import { join } from 'node:path';
import {
  INK,
  MOUTH,
  MOUTH_SHUT,
  MOUTH_SMALL,
  ON_DARK,
  ON_LIGHT,
  SMILE,
  scaled,
  TAB,
  tile,
} from './mark';

test('the face is the same on a dark ground and on a light one', () => {
  expect({ ...ON_DARK, bars: '' }).toEqual({ ...ON_LIGHT, bars: '' });
  expect(ON_DARK.bars).not.toBe(ON_LIGHT.bars);
});

test('the icon is black and yellow, and nothing else', () => {
  const svg = tile({ ground: INK, colours: ON_DARK, mouth: MOUTH });
  expect(new Set(svg.match(/#[0-9a-f]{3,8}/gi))).toEqual(new Set([INK, SMILE]));
  expect(tile(TAB).match(/#[0-9a-f]{3,8}/gi)).toEqual(svg.match(/#[0-9a-f]{3,8}/gi));
});

test('in a tab every edge of the mark is a whole pixel', () => {
  const svg = tile(TAB);
  expect(svg).toContain('translate(1 2)"');
  expect(svg).toContain(MOUTH_SMALL);
  expect(svg).not.toContain('scale(');
});

test('a smaller mark stands in the middle of its tile', () => {
  const svg = tile({ ground: INK, colours: ON_DARK, place: scaled(0.8), corner: 0, mouth: MOUTH });
  expect(svg).toContain('translate(2.4 3.6) scale(0.8)');
  expect(svg).toContain('rx="0"');
  expect(svg).toContain(MOUTH);
});

test('the pages that need no other file have the face of the others, with its mouth shut', async () => {
  for (const name of ['404', '500']) {
    const html = await Bun.file(join(import.meta.dir, `../site/errors/${name}.html`)).text();
    expect(html).toContain(MOUTH_SHUT);
    expect(html).toContain(SMILE);
    expect(html).toContain(INK);
  }
});
