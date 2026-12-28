// The pages of a PDF over a library that draws nothing: which of them are drawn, and when.
import { expect, test } from '@ultimat3/testing';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El, type FakePage } from '../testing/page';
import { Extras, extraOf } from './extras';
import { pdfBy } from './pdf';

class RenderingCancelledException extends RangeError {}

interface Drawing {
  readonly page: number;
  readonly width: number;
  readonly end: () => void;
}

/** pdf.js, as far as the viewer asks it. */
const aLibrary = (
  pages = 9,
  opens: () => Promise<void> = async () => undefined,
  /** Before a page is there. */
  reads: (page: number) => Promise<void> = async () => undefined,
) => {
  const drawings: Drawing[] = [];
  const said = { destroyed: 0, words: 0 };
  let asks: ((begin: number, end: number) => void) | undefined;
  const got: (readonly [number, number])[] = [];
  const viewport = ({ scale }: { readonly scale: number }) => ({
    width: 600 * scale,
    height: 800 * scale,
    convertToViewportPoint: (x: number, y: number) => [x * scale, (800 - y) * scale],
  });
  const links = [
    { subtype: 'Link', url: 'https://example.com/a', rect: [60, 700, 120, 720] },
    { subtype: 'Link', dest: 'chapter', rect: [60, 600, 120, 620] },
    { subtype: 'Link', dest: [2], rect: [60, 500, 120, 520] },
    { subtype: 'Link', dest: 'nowhere', rect: [60, 400, 120, 420] },
    { subtype: 'Link', rect: [0, 0, 9, 9] },
    { subtype: 'Widget', url: 'https://example.com/b', rect: [0, 0, 9, 9] },
  ];
  const pageOf = (page: number) => ({
    getViewport: viewport,
    render: ({ canvas }: { readonly canvas: El }) => {
      let cancel = (): void => undefined;
      const promise = new Promise<void>((end, reject) => {
        cancel = () => reject(new RenderingCancelledException('cancelled'));
        drawings.push({ page, width: Number(canvas.width), end });
      });
      return { promise, cancel: () => cancel() };
    },
    streamTextContent: () => `words of ${page}`,
    getAnnotations: async () => links,
  });
  const library = {
    RenderingCancelledException,
    VerbosityLevel: { ERRORS: 0 },
    PDFWorker: { create: () => ({ destroy: () => undefined }) },
    PDFDataRangeTransport: class {
      onDataRange(begin: number, bytes: Uint8Array): void {
        got.push([begin, bytes.length]);
      }
      requestDataRange(): void {}
    },
    TextLayer: class {
      constructor(
        private readonly given: { readonly container: El; readonly textContentSource: string },
      ) {}
      async render(): Promise<void> {
        said.words += 1;
        this.given.container.append(this.given.textContentSource);
      }
      cancel(): void {}
    },
    getDocument: ({ range }: { readonly range: { requestDataRange: typeof asks } }) => {
      asks = range.requestDataRange;
      return {
        promise: opens().then(() => ({
          numPages: pages,
          getPage: async (page: number) => {
            await reads(page);
            return pageOf(page);
          },
          getDestination: async (name: string) => (name === 'chapter' ? [{ num: 7 }] : null),
          getPageIndex: async (ref: { readonly num: number } | undefined) => {
            if (ref === undefined) throw new RangeError('no such page');
            return ref.num;
          },
        })),
        destroy: async () => {
          said.destroyed += 1;
        },
      };
    },
  };
  return {
    drawings,
    said,
    got,
    ask: (begin: number, end: number) => asks?.(begin, end),
    load: async () => ({ library: library as never, workerText: 'postMessage(1)' }),
  };
};

class FakeWorker {
  static alive = 0;
  constructor(readonly url: string) {
    FakeWorker.alive += 1;
  }
  terminate(): void {
    FakeWorker.alive -= 1;
  }
}

const FILE = { '/a.pdf': `%PDF-1.7${'x'.repeat(200_000)}` };

const shown = async (page: FakePage, library = aLibrary()) => {
  FakeWorker.alive = 0;
  // Each page 800 high, one under the other; before them come what scrolls and their column.
  let next = -2;
  page.onMade = (el) => {
    if (el.tagName !== 'div') return;
    if (next >= 0) Object.assign(el, { offsetTop: next * 800, offsetHeight: 800 });
    next += 1;
  };
  const at = aStage('/a.pdf', FILE);
  const now = await pdfBy(library.load)(at.stage, at.hooks);
  const scroller = at.el.children[0] as El;
  const pages = (scroller.children[0] as El).children as El[];
  return { ...at, ...library, shown: now, scroller, pages };
};

const settle = () => Bun.sleep(1);

test('what is in the middle is drawn first, and what is far away gives its picture back', async () => {
  using page = aPage({ Worker: FakeWorker });
  const it = await shown(page);
  expect([it.pages.length, it.told.facts]).toEqual([9, 'Page 1 of 9']);
  it.scroller.scrollTop = 1700;
  it.scroller.fire('scroll');
  expect(it.told.facts).toBe('Page 3 of 9');
  page.sight(it.pages.slice(1, 4), true);
  await settle();
  // One at a time, or a phone draws all of them for a while and shows none.
  expect(it.drawings.map(({ page: number }) => number)).toEqual([3]);
  it.drawings[0]?.end();
  await settle();
  expect(it.drawings.map(({ page: number }) => number)).toEqual([3, 2]);
  it.drawings[1]?.end();
  await settle();
  const [canvas] = it.pages[2]?.all('canvas') ?? [];
  expect([canvas?.className === '', it.pages[2]?.textContent]).toEqual([false, 'words of 3']);
  page.sight(it.pages.slice(2, 3), false);
  expect([it.pages[2]?.children.length, canvas?.width]).toEqual([0, 0]);
  it.shown.dispose();
  await settle();
  expect([it.said.destroyed, FakeWorker.alive, page.watching(), page.urls.size]).toEqual([
    1, 0, 0, 0,
  ]);
});

test('one that is out of sight before it was read is not drawn', async () => {
  using page = aPage({ Worker: FakeWorker });
  const third = Promise.withResolvers<void>();
  const reads = async (number: number) => (number === 3 ? third.promise : undefined);
  const it = await shown(page, aLibrary(9, undefined, reads));
  page.sight(it.pages.slice(2, 3), true);
  await settle();
  page.sight(it.pages.slice(2, 3), false);
  third.resolve();
  await settle();
  expect([it.drawings.length, it.pages[2]?.children.length]).toEqual([0, 0]);
  // It is drawn when it comes back.
  page.sight(it.pages.slice(2, 3), true);
  await settle();
  it.drawings[0]?.end();
  await settle();
  expect(it.pages[2]?.all('canvas')).toHaveLength(1);
  it.shown.dispose();
});

test('after a zoom it is drawn anew, sharp, with the words it has', async () => {
  using page = aPage({ Worker: FakeWorker });
  const it = await shown(page);
  page.sight(it.pages.slice(0, 1), true);
  await settle();
  it.drawings[0]?.end();
  await settle();
  // 600 points in a window of 400.
  expect([it.shown.zoom?.value(), it.drawings[0]?.width]).toEqual(['50%', 400]);
  it.shown.zoom?.larger();
  it.shown.zoom?.larger();
  await Bun.sleep(200);
  expect(it.drawings.map(({ width }) => width)).toEqual([400, 624]);
  // Until then the old one stands there.
  expect(it.pages[0]?.all('canvas')).toHaveLength(1);
  it.drawings[1]?.end();
  await settle();
  expect([it.pages[0]?.all('canvas').length, it.said.words]).toEqual([1, 1]);
  it.shown.dispose();
});

test('a link to the net is told, one into the document goes there', async () => {
  using page = aPage({ Worker: FakeWorker });
  const it = await shown(page);
  page.sight(it.pages.slice(0, 1), true);
  await settle();
  it.drawings[0]?.end();
  await settle();
  const links = it.pages[0]?.all('button') ?? [];
  expect(links.map(({ attributes }) => attributes['aria-label'])).toEqual([
    'https://example.com/a',
    '#',
    '#',
    '#',
  ]);
  const at = links[0]?.style;
  expect([at?.insetInlineStart, at?.insetBlockStart]).toEqual(['10%', '10%']);
  for (const link of links) link.fire('click');
  await settle();
  expect(it.told.links).toEqual(['https://example.com/a']);
  expect(it.pages.flatMap((one, nth) => (one.scrolledTo ? [nth + 1] : []))).toEqual([3, 8]);
  it.shown.dispose();
});

test('the parts it asks for are read from the file, and one that fails is told', async () => {
  using page = aPage({ Worker: FakeWorker });
  const it = await shown(page);
  it.ask(100_000, 150_000);
  await settle();
  expect(it.got).toEqual([[100_000, 50_000]]);
  FILE['/a.pdf'] += 'more';
  it.ask(150_000, 160_000);
  await settle();
  expect(it.told.failures.map((error) => toldIn(error).reason)).toEqual(['changed']);
  it.shown.dispose();
});

test('one with a password says so, and a broken one ends its worker', async () => {
  using page = aPage({ Worker: FakeWorker });
  const fails = async (name: string) => {
    const { stage, hooks } = aStage('/a.pdf', FILE);
    const error = Object.assign(new RangeError(name), { name });
    const library =
      name === 'its first page'
        ? aLibrary(1, undefined, () => Promise.reject(error))
        : aLibrary(name === 'too many' ? 100_000 : 1, async () => {
            if (name !== 'too many') throw error;
          });
    const thrown = await pdfBy(library.load)(stage, hooks).catch((one: unknown) => one);
    expect(library.said.destroyed).toBe(1);
    return [toldIn(thrown).reason, FakeWorker.alive, page.urls.size];
  };
  FakeWorker.alive = 0;
  expect(await fails('PasswordException')).toEqual(['locked', 0, 0]);
  expect(await fails('InvalidPDFException')).toEqual(['broken', 0, 0]);
  expect(await fails('its first page')).toEqual(['broken', 0, 0]);
  // Each has a box in the window, and those alone would stop it.
  expect(await fails('too many')).toEqual(['tooLong', 0, 0]);
});

test('closed while it opens, it ends its worker at once', async () => {
  using page = aPage({ Worker: FakeWorker });
  FakeWorker.alive = 0;
  const { stage, hooks, close } = aStage('/a.pdf', FILE);
  const never = aLibrary(1, () => new Promise(() => undefined));
  const opening = pdfBy(never.load)(stage, hooks).catch((error: Error) => error.name);
  await settle();
  expect(FakeWorker.alive).toBe(1);
  close();
  expect(await opening).toBe('AbortError');
  expect([FakeWorker.alive, page.urls.size]).toEqual([0, 0]);
});

test('a font or a decoder is unpacked, and what is not here is asked for nowhere', async () => {
  const packed = { 'a.wasm': async () => ({ default: btoa('\0asm') }) };
  expect(await extraOf('a.wasm', packed)).toEqual(new Uint8Array([0, 97, 115, 109]));
  await expect(new Extras().fetch({ filename: 'toString' })).rejects.toThrow('toString');
});
