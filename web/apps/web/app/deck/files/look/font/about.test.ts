// What a font says of itself, by tables that are written here field by field.
import { expect, test } from '@ultimat3/testing';
import { aboutOf } from './about';
import { type FontTables, longs, shorts } from './stand-in';
import type { Tag } from './tables';
import { cmap, fvar, map4, name, view } from './testing/made';

const about = (tables: Partial<Record<Tag, FontTables[string]>>) =>
  aboutOf({
    of: new Map(Object.entries(tables).map(([tag, fields]) => [tag as Tag, view(fields)] as const)),
  });

test('a table that ends too early says nothing, and the others still do', () => {
  const letters = cmap([3, 1, map4([0x41, 0x5a, 1])]);
  const said = about({
    'OS/2': shorts(4),
    cmap: letters.slice(0, -4),
    fvar: shorts(1, 0, 16, 2, 3, 20),
    head: longs(0x10000, 0x18000),
    maxp: shorts(),
    name: shorts(0, 4, 100, 3),
  });
  expect(said).toEqual({ version: '1.5', axes: [], isCut: true });
  expect(about({ cmap: letters })).toEqual({ axes: [], runs: [[0x41, 0x5a]], isCut: false });
  // Nor does one name that stands outside take the others with it.
  const [short, long] = [
    name({ id: 1, text: 'Shop' }),
    name({ id: 1, text: 'Shop' }, { id: 2, text: 'Bold' }),
  ];
  expect(about({ name: short.slice(0, -1) })).toEqual({ axes: [], isCut: true });
  expect(about({ name: long.slice(0, -1) })).toEqual({ family: 'Shop', axes: [], isCut: true });
});

test('its names are those for people: in English, and of the whole family', () => {
  const swiss = { platform: 3, language: 0x807 };
  const said = about({
    name: name(
      { id: 1, text: 'Laden', ...swiss },
      { id: 1, text: 'Shop' },
      { id: 1, text: 'Boutique', language: 0x40c },
      { id: 2, text: 'Fett', ...swiss },
      { id: 2, text: 'Bold', language: 0x809 },
      { id: 5, text: 'Version 1.4;\n hinted', platform: 0, encoding: 3 },
      { id: 5, text: 'Version 9', platform: 2 },
    ),
    'OS/2': shorts(4, 500, 700),
    maxp: shorts(1, 0, 45),
    head: longs(0x10000, 0x10000),
  });
  expect(said).toMatchObject({
    family: 'Shop',
    style: 'Bold',
    weight: 700,
    version: '1.4; hinted',
  });
  expect([said.glyphs, said.isCut]).toEqual([45, false]);
  const whole = name(
    { id: 1, text: 'Shop Light' },
    { id: 16, text: 'Shop' },
    { id: 17, text: 'Light' },
  );
  expect(about({ name: whole })).toMatchObject({ family: 'Shop', style: 'Light' });
  // Of an old one of a Mac, whose letters are other ones above the first 128: \x8a is an ä.
  const mac = { platform: 1, encoding: 0, language: 0 };
  expect(about({ name: name({ id: 1, text: 'L\x8aden', ...mac }) }).family).toBe('Läden');
  expect(
    about({ name: name({ id: 1, text: 'Laden', ...mac, language: 2 }) }).family,
  ).toBeUndefined();
});

test('a name is cut where it is no name any more, and nothing unseen stands in it', () => {
  const [long] = [about({ name: name({ id: 1, text: 'ab'.repeat(5000) }) }).family];
  expect(long).toBe(`${'ab'.repeat(128)}…`);
  expect(about({ name: name({ id: 1, text: '\u202eShop\0\x1b[1m' }) }).family).toBe('Shop[1m');
  expect(about({ name: name({ id: 1, text: ' \u200b' }) }).family).toBeUndefined();
  // Nobody knows how heavy nought is.
  expect(about({ 'OS/2': shorts(4, 500, 0) }).weight).toBeUndefined();
});

test('what can be moved: as the font calls it, without what is hidden or makes no sense', () => {
  const said = about({
    name: name({ id: 256, text: 'Weight' }),
    fvar: fvar(
      { tag: 'wght', at: [100, 400, 900], id: 256 },
      { tag: 'slnt', at: [-12.5, 0, 0], id: 300 },
      { tag: 'XTRA', at: [0, 1, 2], isHidden: true },
      { tag: 'wdth', at: [100, 50, 200] },
      { tag: 'opsz', at: [12, 12, 12] },
      { tag: '" 1,', at: [0, 1, 2] },
    ),
  });
  expect(said.axes).toEqual([
    { tag: 'wght', name: 'Weight', least: 100, normal: 400, most: 900 },
    { tag: 'slnt', name: 'slnt', least: -12.5, normal: 0, most: 0 },
  ]);
  expect(said.isCut).toBe(false);
  // As it says it, or a short one would have no length.
  const short = fvar({ tag: 'wght', at: [0, 1 / 65536, 0.003] });
  const least = 1 / 65536;
  expect(about({ fvar: short }).axes).toEqual([
    { tag: 'wght', name: 'wght', least: 0, normal: least, most: 196 * least },
  ]);
  // Each of them has a length of its own, and one that is too short for an axis holds none.
  const cut = [...fvar({ tag: 'wght', at: [1, 2, 3] })].with(5, [2, 16]);
  expect(about({ fvar: cut })).toEqual({ axes: [], isCut: true });
  const many = Array.from({ length: 65 }, () => ({ tag: 'wght', at: [1, 2, 3] }) as const);
  expect(about({ fvar: fvar(...many) })).toEqual({ axes: [], isCut: true });
  expect(about({ fvar: fvar(...many.slice(1)) }).axes).toHaveLength(64);
});
