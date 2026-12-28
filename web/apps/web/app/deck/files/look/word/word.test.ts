import { expect, test } from '@ultimat3/testing';
import { docx, zip } from '../../../../../../../packages/relay/dev/samples/make';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { here, openZip } from '../zip';
import { makerFor } from './safe';
import { wordBy } from './word';

type Library = Awaited<ReturnType<Parameters<typeof wordBy>[0]>>;

/** What a page of a file is asked for as, by a library that was talked into anything. */
const PAGE = {
  tagName: 'section',
  className: 'docx',
  children: [{ tagName: 'script', src: 'https://example.com/x.js', children: ['alert(1)'] }, 'Hi'],
};

const library = () => {
  const names: string[] = [];
  const load = async () => ({
    parseAsync: (async (file: Uint8Array<ArrayBuffer>) => {
      const { entries } = await openZip(here(file));
      names.push(...entries.map(({ name }) => name));
    }) as unknown as Library['parseAsync'],
    renderDocument: (async (_: unknown, { h }: { readonly h: (asked: unknown) => Node }) => [
      h({
        tagName: 'style',
        children: ['.docx p { font-family: Calibri; } :host { position: fixed !important; }'],
      }),
      h(PAGE),
    ]) as unknown as Library['renderDocument'],
  });
  return { names, load };
};

test('its pages stand in a place of their own, as wide as the window', async () => {
  using page = aPage();
  page.onMade = (el) => {
    if (el.tagName === 'section') el.offsetWidth = 800;
  };
  const { names, load } = library();
  const { stage, hooks, el } = aStage('/a.docx', { '/a.docx': docx() });
  const shown = await wordBy(load)(stage, hooks);
  expect(names).toContain('word/document.xml');
  expect(names).toContain('word/media/image1.png');
  const paper = el.all('div').find(({ shadowRoot }) => shadowRoot !== undefined);
  const inside = paper?.shadowRoot;
  expect(inside?.textContent).toBe('alert(1)Hi');
  expect([inside?.all('script').length, inside?.all('section').length]).toEqual([0, 1]);
  const [sheet] = (inside?.adoptedStyleSheets ?? []) as { readonly css: string }[];
  expect(sheet?.css).toStartWith('.docx p { font-family: Calibri, sans-serif; }\n');
  expect(sheet?.css).not.toContain('position');
  expect([shown.zoom?.value(), paper?.style.zoom]).toEqual(['50%', '0.5']);
  shown.dispose();
  expect(page.watching()).toBe(0);
});

test('one of the old kind says so, and one that is too much inside is not unpacked', async () => {
  using _ = aPage();
  const reason = async (file: Uint8Array) => {
    const { stage, hooks } = aStage('/a.doc', { '/a.doc': file });
    const thrown = await wordBy(library().load)(stage, hooks).catch((error: unknown) => error);
    return toldIn(thrown).reason;
  };
  const old = Uint8Array.from('\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1....', (sign) => sign.charCodeAt(0));
  expect(await reason(old)).toBe('oldWord');
  expect(await reason(new Uint8Array(100))).toBe('broken');
  const zeros = new Uint8Array(70 * 1024 * 1024);
  expect(await reason(zip({ 'dir/': '', a: zeros, b: zeros }))).toBe('tooBig');
});

test('what would stop the page is refused: text of many megabytes, or a few lines said often', async () => {
  using _ = aPage();
  const { names, load } = library();
  const reason = async (files: Parameters<typeof zip>[0], loads: typeof load = load) => {
    const { stage, hooks } = aStage('/a.docx', { '/a.docx': zip(files) });
    const thrown = await wordBy(loads)(stage, hooks).then(
      () => undefined,
      (error: unknown) => error,
    );
    return thrown === undefined ? undefined : toldIn(thrown).reason;
  };
  // The text of a part counts, and not what the part is called.
  const text = `<w:p/>${' '.repeat(5 * 1024 * 1024)}`;
  expect(await reason({ 'word/document.xml': text, 'word/one.png': text })).toBe('tooLong');
  expect(names).toEqual([]);
  // Neither does a letter in it that is none, and what is no text is not counted.
  const odd = Buffer.concat([Buffer.from('<!--'), Buffer.from([0xff]), Buffer.from(`-->${text}`)]);
  expect(await reason({ 'word/document.xml': odd, 'word/one.bin': odd })).toBe('tooLong');
  await reason({ 'word/document.xml': text, 'word/one.odttf': new Uint8Array(9e6) });
  expect(names).toEqual(['word/document.xml', 'word/one.odttf']);

  // These the library would hold against a pattern for hours, by whatever name the part goes.
  const long = `a${' '.repeat(300)}`;
  for (const bad of [
    `<w:rFonts w:ascii="${long}"/>`,
    `<w:sz w:val="${'1'.repeat(300)}"/>`,
    `<wp:posOffset>${'1'.repeat(300)}</wp:posOffset>`,
    '<w:p/>'.repeat(1_000_000),
  ]) {
    expect(await reason({ 'word/one.png': `<w:document>${bad}</w:document>` })).toBe('tooLong');
  }
  const kept = `<w:docVar w:name="a" w:val="${long}"/><w:docPr descr="${long}"/><w:t>${long}</w:t>`;
  expect(await reason({ 'word/document.xml': `<w:document>${kept}</w:document>` })).toBeUndefined();

  // One header on each of many pages is drawn as often.
  const header = { tagName: 'p', children: ['of'] };
  const many = async () => ({
    ...(await load()),
    renderDocument: (async (_: unknown, { h }: { readonly h: (asked: unknown) => Node }) =>
      Array.from({ length: 1e6 }, () => h(header))) as unknown as Library['renderDocument'],
  });
  expect(await reason({ 'word/document.xml': '<w:p/>' }, many)).toBe('tooLong');
});

test('only what shows something is made, with nothing on it that loads or runs', () => {
  using _ = aPage();
  const links: string[] = [];
  const { h, css } = makerFor('Picture', (address) => links.push(address));
  const make = (asked: Parameters<typeof h>[0]) => h(asked) as unknown as El;
  for (const tagName of ['script', 'iframe', 'object', 'embed', 'form', 'input', 'link', 'base']) {
    expect(make({ tagName, src: 'x', srcdoc: 'x', children: ['words'] }).tagName).toBe('span');
  }
  const svg = 'http://www.w3.org/2000/svg';
  expect(make({ ns: svg, tagName: 'path' }).tagName).toBe('path');
  expect(make({ ns: svg, tagName: 'foreignObject' }).tagName).toBe('span');
  expect(make({ ns: 'http://other', tagName: 'path' }).tagName).toBe('span');

  const cell = make({
    tagName: 'td',
    className: 'a',
    colSpan: 2,
    rowSpan: 'x',
    onclick: 'alert(1)',
    style: { fontFamily: 'Courier New' },
    children: [null, make({ tagName: 'b' }) as never, { tagName: '#comment' }],
  });
  expect(cell.attributes).toEqual({ class: 'a', colspan: '2' });
  expect([cell.style.fontFamily, cell.onclick]).toEqual(['Courier New, monospace', undefined]);
  expect(make({ tagName: 'p', style: 'color: red' }).style.cssText).toBe('color: red;');
  // A drawing in it can say where it stands, and what it is painted with.
  const placed = 'position: fixed; left: 0; background: url(https://example.com/who.png)';
  expect(make({ tagName: 'div', style: placed }).style.cssText).toBe('left: 0;');
  expect(make({ tagName: 'img', src: 'https://example.com/who.png' }).attributes).toEqual({
    alt: 'Picture',
  });
  // The library sets the address of a picture later: one from the file, and never a drawing.
  const image = make({ tagName: 'img' });
  for (const src of [
    null,
    'https://example.com/a.png',
    'data:image/svg+xml;base64,PHN2Zz4=',
    // A browser drops these before it reads the rest.
    ' data:image/svg\t+xml;base64,PHN2Zz4=',
    'da\nta:IMAGE/s\r\nvg+xml;base64,PHN2Zz4=',
    'data:text/html,a',
    'data:image/png',
  ]) {
    image.src = src;
    expect(image.attributes).toEqual({ alt: 'Picture' });
  }
  image.src = 'data:image/png;base64,AA==';
  expect(image.attributes.src).toBe('data:image/png;base64,AA==');
  const some = make({ tagName: '#fragment', children: ['a', 'b'] });
  expect([some.textContent, css]).toEqual(['ab', []]);

  // A style takes over all of another one, and thousands take that.
  expect(() => make({ tagName: 'style', children: ['a'.repeat(5 * 1024 * 1024)] })).toThrow(
    'tooLong',
  );

  // A link says where it leads before anything opens.
  const link = make({ tagName: 'a', href: 'https://example.com', children: ['there'] });
  expect([link.attributes.role, link.attributes.href, link.title]).toEqual([
    'link',
    undefined,
    'https://example.com',
  ]);
  link.fire('click');
  link.fire('keydown', { key: 'Enter' });
  link.fire('keydown', { key: 'a' });
  make({ tagName: 'a' }).fire('click');
  expect(links).toEqual(['https://example.com', 'https://example.com', '']);
});
