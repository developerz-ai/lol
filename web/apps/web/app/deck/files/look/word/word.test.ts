import { expect, test } from '@ultimat3/testing';
import { docx, zip } from '../../../../../../../packages/relay/dev/samples/make';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { here, openZip } from '../zip';
import { makerFor } from './safe';
import { wordBy } from './word';

/** With the names a browser asks for: without them it refuses the part before anybody counts. */
const DOCUMENT =
  '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing">';

type Library = Awaited<ReturnType<Parameters<typeof wordBy>[0]>>;

/** A file as the library has it, with nothing in it. */
const FILE = { loadDocumentImage: async () => null };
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
      return { ...FILE };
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
    // One in another would be read once more for each around it.
    '<wp:posOffset><wp:posOffset/></wp:posOffset>',
    `<w:r ${Array.from({ length: 9000 }, (_, at) => `a${at}=""`).join(' ')}/>`,
    '<w:p/>'.repeat(1_000_000),
    '<w:x>'.repeat(300) + '</w:x>'.repeat(300),
  ]) {
    expect(await reason({ 'word/one.png': `${DOCUMENT}${bad}</w:document>` })).toBe('tooLong');
  }
  // What other programs keep in it, a drawing with a place for each letter, and what is only read.
  const kept = [
    `<w:docVar w:name="a" w:val="${long}"/><w:docPr descr="${long}"/><w:t>${long}</w:t>`,
    `<w:sdtPr><w:tag w:val="MENDELEY_CITATION_v3_${long}"/></w:sdtPr><w:lvlText w:val="${long}"/>`,
    `<text x="${long}"><tspan y="${long}"/></text><wp:posOffset>914400</wp:posOffset>`,
  ].join('');
  expect(await reason({ 'word/document.xml': `${DOCUMENT}${kept}</w:document>` })).toBeUndefined();

  // One header on each of many pages is drawn as often.
  const header = { tagName: 'p', children: ['of'] };
  const many = async () => ({
    ...(await load()),
    renderDocument: (async (_: unknown, { h }: { readonly h: (asked: unknown) => Node }) =>
      Array.from({ length: 1e6 }, () => h(header))) as unknown as Library['renderDocument'],
  });
  expect(await reason({ 'word/document.xml': '<w:p/>' }, many)).toBe('tooLong');
});

test('a list is looked through for each that names something in it: both together are bounded', async () => {
  using _ = aPage();
  const { load } = library();
  const reason = async (name: string, inside: string) => {
    const { stage, hooks } = aStage('/a.docx', { '/a.docx': zip({ [name]: `<a>${inside}</a>` }) });
    const thrown = await wordBy(load)(stage, hooks).catch((error: unknown) => error);
    return toldIn(thrown).reason;
  };
  const list = (id: string, levels: number) =>
    `<w:abstractNum w:abstractNumId="${id}">${'<w:lvl/>'.repeat(levels)}</w:abstractNum>`;
  const use = (id: string) => `<w:num><w:abstractNumId w:val="${id}"/></w:num>`;
  const own = Array.from({ length: 2000 }, (_, at) => list(`${at}`, 9) + use(`${at}`)).join('');
  expect(await reason('word/numbering.xml', own)).toBe('broken');
  for (const bad of [
    // Two of one name are both meant.
    list('1', 500).repeat(2) + use('1').repeat(1000),
    list('1', 9).replace(' w:abstractNumId="1"', '').repeat(200) + '<w:num/>'.repeat(1000),
    list('1', 50_000) + use('2').repeat(5000),
    list('1', 50_000) + '<w:numPicBullet/>'.repeat(5000),
  ]) {
    expect(await reason('word/numbering.xml', bad)).toBe('tooLong');
  }
  const links = '<Relationship Id="a"/>';
  const rels = 'word/_rels/document.xml.rels';
  expect(await reason(rels, links.repeat(4000))).toBe('broken');
  for (const name of [rels, `${rels}/.`, '[Content_Types].xml']) {
    expect(await reason(name, links.repeat(6000))).toBe('tooLong');
  }
  expect(await reason('word/document.xml', '<w:p/>'.repeat(6000))).toBe('broken');
});

test('the library gets the text that was looked through, and not what its own reader makes of it', async () => {
  using _ = aPage();
  const got: Record<string, string> = {};
  const load = async () => ({
    ...(await library().load()),
    parseAsync: (async (file: Uint8Array<ArrayBuffer>) => {
      const zipped = await openZip(here(file));
      for (const entry of zipped.entries) {
        got[entry.name] = Buffer.from(await zipped.unpack(entry, 1e6)).toString('latin1');
      }
      return { ...FILE };
    }) as unknown as Library['parseAsync'],
  });
  // To that one two bytes are always one letter: `C0 BC` is a `<`, and so is `C0 3C`.
  const [hidden, png] = ['\xc0\xbcw:p/>', '\x89PNG\xc0\xbc'];
  const files = {
    a: `<w:t>\xc3\xa9${hidden}</w:t>`,
    b: hidden,
    c: ` \xef\xbb\xbf\n${hidden}`,
    d: '\xef;?<w:p/>',
    e: png,
    f: '\xef\xbb\xbf<w:t>é</w:t>',
  };
  const packed = zip(
    Object.fromEntries(
      Object.entries(files).map(([name, text]) => [name, Buffer.from(text, 'latin1')]),
    ),
  );
  const { stage, hooks } = aStage('/a.docx', { '/a.docx': packed });
  await wordBy(load)(stage, hooks);
  const odd = '\xef\xbf\xbd';
  expect(got).toEqual({
    a: `<w:t>\xc3\xa9${odd}${odd}w:p/></w:t>`,
    b: '',
    c: '',
    d: '',
    e: png,
    f: `<w:t>${odd}</w:t>`,
  });
});

test('a picture that stands on each page is unpacked once, and that of a list written once', async () => {
  using _ = aPage();
  const asked: string[] = [];
  const got: unknown[] = [];
  const documentPart = { path: 'word/document.xml' };
  const load = async () => ({
    parseAsync: async () => ({
      documentPart,
      numberingPart: { path: 'word/numbering.xml' },
      getPathById: (part: { readonly path: string } | undefined, id: string) =>
        part === undefined ? null : `${part.path}/${id}`,
      loadDocumentImage: async (id: string, part?: { readonly path: string }) => {
        asked.push(`${part?.path} ${id}`);
        return id;
      },
    }),
    renderDocument: (async (file: Awaited<ReturnType<Library['parseAsync']>>) => {
      const header = { path: 'word/header1.xml' };
      for (const part of [undefined, null, documentPart, header]) {
        got.push(await file.loadDocumentImage('a', part));
      }
      got.push(await file.loadNumberingImage('b'));
      // The library goes on without it.
      await expect(file.loadNumberingImage('b')).rejects.toThrow();
      return [];
    }) as unknown as Library['renderDocument'],
  });
  const { stage, hooks } = aStage('/a.docx', { '/a.docx': docx() });
  await wordBy(load)(stage, hooks);
  expect(got).toEqual(['a', 'a', 'a', 'a', 'b']);
  expect(asked).toEqual(['word/document.xml a', 'word/header1.xml a', 'word/numbering.xml b']);
});

test('only what shows something is made, with nothing on it that loads or runs', async () => {
  using page = aPage();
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
    await Bun.sleep(1);
    expect([src, image.attributes]).toEqual([src, { alt: 'Picture' }]);
  }
  // One that is measured first, and has too many pixels or not.
  for (const [naturalWidth, src] of [
    [16_000, undefined],
    [8_000, 'data:image/png;base64,AA=='],
  ] as const) {
    page.onMade = (el) => void Object.assign(el, { naturalWidth, naturalHeight: 8_000 });
    image.src = 'data:image/png;base64,AA==';
    await Bun.sleep(1);
    expect(image.attributes.src).toBe(src as string);
  }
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
