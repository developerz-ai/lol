// The page of a font, in a browser that takes any bytes for one but those it is told not to.

import { expect, test } from '@ultimat3/testing';
import { ttf } from '../../../../../../../packages/relay/dev/samples/font';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { font } from './font';
import { aFont, cmap, fvar, map4, map12, name, woff, woff2 } from './testing/made';

/** As wide as the box that stands in for a letter which is not there. */
const BOX = 613;

interface Browser extends Disposable {
  /** The fonts that are on the page. */
  readonly fonts: Set<{ readonly family: string }>;
}

/** `letters`: those the browser draws of the font; `refused` is a font it does not take. */
const aBrowser = ({ letters = '', refused = false } = {}): Browser => {
  const fonts: Browser['fonts'] = new Set();
  let nth = 0;
  class Face {
    readonly isRefused = refused && nth++ === 0;
    constructor(readonly family: string) {}
    async load(): Promise<void> {
      if (this.isRefused) throw new SyntaxError('OTS parsing error');
    }
  }
  const page = aPage({ FontFace: Face });
  Object.assign(document, { fonts });
  page.onMade = (el) => {
    if (el.tagName !== 'canvas') return;
    const pen = {
      font: '',
      measureText: (sign: string) => ({
        // Both fonts are asked for, and the first has some letters.
        width: pen.font.includes(',') && letters.includes(sign) ? 500 : BOX,
      }),
    };
    el.getContext = () => pen;
  };
  return { fonts, [Symbol.dispose]: () => page[Symbol.dispose]() };
};

const shownOf = async (bytes: Uint8Array, path = '/a.ttf') => {
  const { stage, hooks, el, told } = aStage(path, { [path]: bytes });
  const shown = await font(stage, hooks);
  const [scroller] = el.all('div');
  const [page] = scroller?.all('div') ?? [];
  const of = (tag: string, sort: string): readonly El[] =>
    el.all(tag).filter(({ className }) => className.includes(sort));
  const texts = (els: readonly El[]): readonly string[] => els.map((each) => each.textContent);
  return {
    el,
    told,
    shown,
    texts,
    page: page ?? expect.unreachable('no page'),
    scroller,
    lines: () => el.all('p').filter(({ dataset }) => dataset.size !== undefined),
    /** The names over its parts. */
    parts: () => texts(el.all('h3')),
    signs: () => texts(el.all('li')),
    status: () => el.all('p').find(({ attributes }) => attributes.role === 'status')?.textContent,
    notes: () => texts(of('p', 'note')).filter(Boolean),
    traits: () => {
      const values = texts(el.all('dd'));
      return Object.fromEntries(texts(el.all('dt')).map((word, at) => [word, values[at]]));
    },
    field: () =>
      el.all('input').find(({ type }) => type === 'text') ?? expect.unreachable('no field'),
    sliders: () => el.all('input').filter(({ type }) => type === 'range'),
  };
};

const reasonOf = async (bytes: Uint8Array): Promise<unknown> => {
  const { stage, hooks } = aStage('/a.ttf', { '/a.ttf': bytes });
  return font(stage, hooks).then(
    () => undefined,
    (error: unknown) => toldIn(error).reason,
  );
};

/** A to Z and a to z, by the same glyphs. */
const LATIN = map4([0x41, 0x5a, 1], [0x61, 0x7a, 1]);

test('what the browser refuses is damaged, several fonts are not one, and nothing stays behind', async () => {
  using browser = aBrowser({ refused: true });
  expect(await reasonOf(ttf())).toBe('broken');
  expect(await reasonOf(new TextEncoder().encode('ttcf'.repeat(20)))).toBe('manyFonts');
  expect(await reasonOf(new TextEncoder().encode('Not found'.repeat(20)))).toBe('broken');
  expect(await reasonOf(new Uint8Array(64 * 1024 * 1024 + 1))).toBe('tooBig');
  expect(browser.fonts.size).toBe(0);
});

test('a window that is closed while the font loads leaves none on the page', async () => {
  using browser = aBrowser();
  const { stage, hooks, close, el } = aStage('/a.ttf', { '/a.ttf': ttf() });
  const drawing = font(stage, hooks);
  close();
  await expect(drawing).rejects.toThrow();
  expect([browser.fonts.size, el.children.length]).toEqual([0, 0]);
});

test('a font is its names, a sentence from large to small, and its own letters', async () => {
  using browser = aBrowser();
  const it = await shownOf(ttf());
  expect(it.traits()).toEqual({
    Family: 'Shop Brand',
    Style: 'Regular',
    Weight: '400',
    Version: '1.4',
    Scripts: 'Latin',
  });
  expect(it.told.facts).toMatch(/^TrueType · \d+ glyphs$/);
  // The name the page knows it by is its own, and behind it stand boxes and nothing else.
  const families = [...browser.fonts].map(({ family }) => family);
  expect(it.page.style.getPropertyValue('--own')).toBe(families.join(', '));
  expect(new Set(families).size).toBe(2);
  expect(it.lines().map(({ dataset, style }) => [dataset.size, style.fontSize])).toEqual([
    ['64', '4rem'],
    ['40', '2.5rem'],
    ['28', '1.75rem'],
    ['20', '1.25rem'],
    ['16', '1rem'],
    ['12', '0.75rem'],
  ]);
  expect(new Set(it.texts(it.lines()))).toEqual(
    new Set(['The quick brown fox jumps over the lazy dog']),
  );
  // Nor is it once more under the name of its letters.
  expect(
    it.el.all('p').filter(({ textContent }) => textContent.startsWith('The quick')),
  ).toHaveLength(6);
  // Read once to somebody who hears it.
  expect(it.lines().filter(({ attributes }) => attributes['aria-hidden'] !== 'true')).toHaveLength(
    1,
  );
  expect(it.parts()).toEqual(['Latin', 'Digits and signs']);
  expect(it.page.textContent).toContain('0 1 2 3 4 5 6 7 8 9');
  // It has a comma and no semicolon.
  expect(it.page.textContent).toContain(". , : ! ? & - '");
  expect(it.notes()).toEqual([]);
  expect(it.shown.scroller as unknown).toBe(it.scroller);
  it.shown.dispose();
  expect(browser.fonts.size).toBe(0);
});

test('one shows its own words, and is told which letters are none of the font', async () => {
  using _ = aBrowser();
  const it = await shownOf(ttf());
  const field = it.field();
  const type = (words: string): void => {
    field.value = words;
    field.fire('input');
  };
  type('Héllo жé <b>\u200d');
  expect(new Set(it.texts(it.lines()))).toEqual(new Set(['Héllo жé <b>\u200d']));
  expect(it.status()).toBe('Not in this font: é ж < >');
  type(Array.from({ length: 100 }, (_, at) => String.fromCodePoint(0x4e00 + at)).join(''));
  expect(it.status()?.split(' ')).toHaveLength(4 + 20);
  type('');
  const sentence = 'The quick brown fox jumps over the lazy dog';
  expect([it.status(), it.texts(it.lines())[0], field.placeholder]).toEqual([
    '',
    sentence,
    sentence,
  ]);
});

test('each axis of a variable font is moved by a slider with its name', async () => {
  using _ = aBrowser();
  const bytes = aFont(27, {
    cmap: cmap([3, 1, LATIN]),
    name: name({ id: 256, text: 'Weight' }),
    fvar: fvar(
      { tag: 'wght', at: [100, 400, 900], id: 256 },
      { tag: 'slnt', at: [-10, 0, 0], id: 257 },
    ),
  });
  const it = await shownOf(woff(bytes), '/a.woff');
  expect(it.told.facts).toBe('WOFF · 27 glyphs');
  const labels = it.el.all('label').filter((each) => each.all('output').length > 0);
  expect(it.texts(labels)).toEqual(['Weight wght400', 'slnt0']);
  const [weight, slant] = it.sliders();
  expect([weight?.min, weight?.value, weight?.max]).toEqual(['100', '400', '900']);
  expect([slant?.min, slant?.value, slant?.max]).toEqual(['-10', '0', '0']);
  const moved = (): string => it.page.style.getPropertyValue('--moved');
  expect(moved()).toBe('');
  Object.assign(weight ?? {}, { value: '712.3456' });
  weight?.fire('input');
  expect(moved()).toBe('"wght" 712.35, "slnt" 0');
  Object.assign(slant ?? {}, { value: '-4' });
  slant?.fire('input');
  expect(moved()).toBe('"wght" 712.35, "slnt" -4');
  expect(it.texts(labels)).toEqual(['Weight wght712.35', 'slnt-4']);
});

test('a font of icons is its signs with their code points, some with each press', async () => {
  using _ = aBrowser();
  const it = await shownOf(aFont(301, { cmap: cmap([3, 1, map4([0xe000, 0xe12b, 1])]) }));
  expect(it.traits().Scripts).toBeUndefined();
  expect(it.parts()).toEqual(['All of its signs']);
  // Nothing stands for them in the font of the page.
  expect(it.field().placeholder).toBeUndefined();
  expect(it.texts(it.lines())[0]).toBe(
    Array.from({ length: 12 }, (_, at) => String.fromCodePoint(0xe000 + at)).join(''),
  );
  expect(it.signs()).toHaveLength(120);
  expect(it.signs()[1]).toBe('\ue001U+E001');
  const [more] = it.el.all('button');
  expect(more?.hidden).toBe(false);
  more?.fire('click');
  expect([it.signs().length, more?.hidden]).toEqual([240, false]);
  more?.fire('click');
  expect([it.signs().length, more?.hidden]).toEqual([300, true]);
  expect(it.signs().at(-1)).toBe('\ue12bU+E12B');
});

test('icons beside letters stand by themselves, and signs of no known system are all shown', async () => {
  using _ = aBrowser();
  const both = map12([
    [0x20, 0x20, 1],
    [0x41, 0x5a, 1],
    [0x61, 0x7a, 1],
    [0x2190, 0x2193, 1],
    [0xe000, 0xe001, 1],
    [0xf0000, 0xf0000, 1],
  ]);
  const icons = await shownOf(aFont(27, { cmap: cmap([3, 10, both]) }));
  expect(icons.parts()).toEqual(['Latin', 'Icons and signs of its own']);
  expect(icons.signs()).toEqual(['\ue000U+E000', '\ue001U+E001', '\u{f0000}U+F0000']);
  // Blanks, joiners and half letters are not seen, so none has a place.
  const odd = map12([
    [0x20, 0x20, 1],
    [0x200b, 0x200f, 1],
    [0xd800, 0xd801, 1],
    [0xfe0f, 0xfe0f, 1],
    [0x1f600, 0x1f601, 1],
  ]);
  const faces = await shownOf(aFont(27, { cmap: cmap([3, 10, odd]) }));
  expect(faces.parts()).toEqual(['All of its signs']);
  expect(faces.signs()).toEqual(['😀U+1F600', '😁U+1F601']);
});

test('where its tables are not opened, its letters are told by how the browser draws them', async () => {
  const { DecompressionStream: real } = globalThis;
  globalThis.DecompressionStream = class {
    constructor() {
      throw new TypeError('no Brotli');
    }
  } as never;
  try {
    using _ = aBrowser({ letters: 'אבגדהוזחטיךכלםמןנסעףפץצקרשת0\ue005' });
    const it = await shownOf(woff2(ttf()), '/a.woff2');
    expect(it.told.facts).toBe('WOFF2');
    expect(it.traits()).toEqual({ Scripts: 'Hebrew' });
    expect(it.notes()).toEqual([expect.stringContaining('does not open the tables of a WOFF2')]);
    expect(it.lines()[0]?.lang).toBe('he');
    expect(it.texts(it.lines())[0]).toBe('דג סקרן שט בים מאוכזב ולפתע מצא חברה');
    expect(it.parts()).toEqual(['Hebrew', 'Digits and signs', 'Icons and signs of its own']);
    expect(it.signs()).toEqual(['\ue005U+E005']);
  } finally {
    globalThis.DecompressionStream = real;
  }
});

test('with its tables opened a WOFF2 is as any other', async () => {
  using _ = aBrowser();
  const it = await shownOf(woff2(ttf()), '/a.woff2');
  expect([it.traits().Family, it.traits().Scripts, it.notes()]).toEqual([
    'Shop Brand',
    'Latin',
    [],
  ]);
});

test('damage in what it says of itself is said, and what is drawn is still its own', async () => {
  using _ = aBrowser({ letters: 'x' });
  const bytes = aFont(27, { cmap: cmap([3, 1, LATIN]).slice(0, 20) });
  const it = await shownOf(bytes);
  expect(it.notes()).toEqual([expect.stringContaining('Some of its tables are damaged')]);
  expect([it.traits().Family, it.traits().Scripts]).toEqual(['Box', undefined]);
  expect([it.parts(), it.signs()]).toEqual([[], []]);
  // A browser that gives no pen for drawing knows no letter.
  using page = aPage({
    FontFace: class {
      load = async () => undefined;
    },
  });
  Object.assign(document, { fonts: new Set() });
  page.onMade = (el) => Object.assign(el, { getContext: () => null });
  expect((await shownOf(bytes)).parts()).toEqual([]);
});

test('each writing system but the first has its sentence beside its letters', async () => {
  using _ = aBrowser();
  const two = map4([0x41, 0x5a, 1], [0x61, 0x7a, 1], [0x5d0, 0x5ea, 1]);
  const it = await shownOf(aFont(28, { cmap: cmap([3, 1, two]) }));
  const [latin, hebrew] = it.el.all('section').map((part) => part.all('p'));
  expect(latin?.map(({ lang }) => lang)).toEqual(['en', 'en']);
  expect(it.texts(hebrew ?? [])).toEqual([
    'דג סקרן שט בים מאוכזב ולפתע מצא חברה',
    'א ב ג ד ה ו ז ח ט י ך כ ל ם מ ן נ ס ע ף פ ץ צ ק ר ש ת',
  ]);
});
