import { expect, test } from '@ultimat3/testing';
import { drawing, mark } from '../../../../../../../packages/relay/dev/samples/make';
import { aPage } from '../testing/page';
import { MOST_WORK, workIn } from './work';

const svg = (inside: string, more = '') =>
  `<svg xmlns="http://www.w3.org/2000/svg" ${more}>${inside}</svg>`;
const isRefused = (inside: string, more = ''): boolean => workIn(svg(inside, more)) > MOST_WORK;

/** `a0`, and `a1` to `a8`, each of them ten times the one before. */
const nested = (wrap: (id: string, inside: string) => string, again: (id: string) => string) =>
  Array.from({ length: 9 }, (_, at) =>
    wrap(`a${at}`, at === 0 ? '<rect/>' : again(`a${at - 1}`).repeat(10)),
  ).join('');

test('what drawings are made of is far from the limit, however long they are', () => {
  using _ = aPage();
  for (const file of [drawing(), mark()]) {
    expect(workIn(new TextDecoder().decode(file))).toBeLessThan(200);
  }
  const symbol = '<symbol id="a"><path d="M0 0h9v9"/><circle r="3"/></symbol>';
  expect(isRefused(symbol + '<use href="#a"/>'.repeat(5000))).toBe(false);
  expect(isRefused('<rect width="9" fill="#abc"/>'.repeat(100_000))).toBe(false);
  // Shadows, colours that run into another, hatches, arrows.
  const shadow = '<filter id="s"><feOffset/><feGaussianBlur stdDeviation="2"/><feBlend/></filter>';
  expect(isRefused(shadow + '<g filter="url(#s)"><rect/></g>'.repeat(200))).toBe(false);
  const stops = `<linearGradient id="s">${'<stop/>'.repeat(20)}</linearGradient>`;
  expect(isRefused(stops + '<rect fill="url(#s)"/>'.repeat(20_000))).toBe(false);
  const hatch = '<pattern id="s"><path/><path/></pattern><marker id="m"><path/></marker>';
  expect(
    isRefused(hatch + '<path d="M0 0L9 9" fill="url(#s)" marker-end="url(#m)"/>'.repeat(9000)),
  ).toBe(false);
  expect(isRefused('<style>.a { fill: var(--ink, red); clip-path: url(#c); }</style>')).toBe(false);
  expect(isRefused('<style>@import url("https://example.com/a.css"); a{}</style>')).toBe(false);
});

test('a few lines that are a billion shapes are refused, by whatever name they are drawn', () => {
  using _ = aPage();
  const group = (id: string, inside: string) => `<g id="${id}">${inside}</g>`;
  const uses = nested(group, (id) => `<use href="#${id}"/>`);
  expect(workIn(svg(uses))).toBeGreaterThan(1e8);
  expect(isRefused(nested(group, (id) => `<use xlink:href=" #${id}"/>`))).toBe(true);
  expect(isRefused(nested(group, (id) => `<use href="#%61${id.slice(1)}"/>`))).toBe(true);
  const by = (tag: string, property: string) =>
    nested(
      (id, inside) => `<${tag} id="${id}">${inside}</${tag}>`,
      (id) => `<rect ${property}="url(#${id})"/>`,
    );
  expect(isRefused(by('pattern', 'fill'))).toBe(true);
  expect(isRefused(by('mask', 'mask'))).toBe(true);
  expect(isRefused(by('clipPath', 'clip-path'))).toBe(true);
  expect(
    isRefused(
      nested(
        (id, inside) => `<mask id="${id}">${inside}</mask>`,
        (id) => `<rect style="mask: url(#${id})"/>`,
      ),
    ),
  ).toBe(true);
  // One inside another, and a long line of names: each is made anew for each before it.
  const inside = (text: string) => `data:image/svg+xml;base64,${btoa(text)}`;
  const many = svg('<rect/>'.repeat(3000));
  expect(isRefused(`<image href="${inside(many)}"/>`)).toBe(false);
  expect(isRefused(`<image href="${inside(many)}"/>`.repeat(100))).toBe(true);
  expect(isRefused(`<image href="data:image/svg+xml,${encodeURIComponent(svg(uses))}"/>`)).toBe(
    true,
  );
  // Spelled as a browser reads it, and one that is brought later: of several, only in `values`.
  const bomb = `<svg xmlns="http://www.w3.org/2000/svg">${uses}</svg>`;
  const letters = `da&#9;ta:image/s&#10;vg+xml;bas&#9;e64,${btoa(bomb)}`;
  const signs = `data:image/svg+xml,${encodeURIComponent(bomb).replaceAll('%3Cuse', '%3Cu&#9;se')}`;
  for (const address of [letters, signs]) {
    expect(isRefused(`<image xlink:href="${address}"/>`)).toBe(true);
    const later = `<set attributeName="href" to="${address}"/>`;
    expect(isRefused(`<image>${later}</image>`)).toBe(true);
    expect(isRefused(`<image id="i"/>${later.replace('<set', '<set href="#i"')}`)).toBe(true);
  }
  const several = `a.png; ${signs.replaceAll('&#9;', '')}`;
  expect(isRefused(`<image><animate attributeName="href" values="${several}"/></image>`)).toBe(
    true,
  );
  expect(isRefused('<image href="data:image/png;base64,AA"/>')).toBe(false);
  expect(isRefused('<image href="data:text/c&#9;ss,a"/>')).toBe(true);
  const line = Array.from({ length: 1000 }, (_, at) =>
    group(`c${at + 1}`, `<use href="#c${at}"/>`),
  );
  expect(isRefused(group('c0', '<rect/>') + line.join(''))).toBe(true);
});

test('a drawing in a drawing has to be the same to every browser, or nobody knows what is in it', () => {
  using _ = aPage();
  const one = svg('<rect/>');
  const shown = (address: string) => workIn(svg(`<image href="${address}"/>`));
  const latin = (text: string) => btoa(text);
  const wide = String.fromCharCode(0xff, 0xfe) + [...one].map((sign) => `${sign}\0`).join('');
  const said = (encoding: string) => `<?xml version="1.0" encoding="${encoding}"?>${one}`;
  for (const address of [
    `data:image/svg+xml;base64,${latin(one)}`,
    `data:image/svg+xml;base64,${latin(one).replaceAll('P', 'P&#10;')}`,
    `data:image/svg+xml;charset=utf-8,${encodeURIComponent(one)}`,
    `data:image/svg+xml;charset=&quot;UTF-8&quot;;base64,${latin(said('utf-8'))}`,
    `data:image/svg+xml;base64,${latin(said('UTF-8'))}`,
  ]) {
    expect([address, Math.round(shown(address))]).toEqual([address, 5]);
  }
  for (const address of [
    // Without the tab it is an element that nobody knows, and draws nothing.
    `data:image/svg+xml,${encodeURIComponent(one).replace('rect', 'rect&#9;')}`,
    `data:image/svg+xml;ba&#9;se64,${encodeURIComponent(one)}`,
    // In letters of two bytes, or in others that take two together.
    `data:image/svg+xml;base64,${latin(wide)}`,
    `data:image/svg+xml;base64,${latin(`${one}\0`)}`,
    `data:image/svg+xml;charset=shift_jis;base64,${latin(one)}`,
    `data:image/svg+xml;base64,${latin(said('shift_jis'))}`,
    `data:image/svg+xml;base64,${latin(said('utf-8&quot; encoding=&quot;gbk').replaceAll('&quot;', '"'))}`,
  ]) {
    expect([address, shown(address)]).toEqual([address, Infinity]);
  }
});

test('one that leads back to itself has no end', () => {
  using _ = aPage();
  expect(workIn(svg('<g id="a"><use href="#a"/></g>'))).toBe(Infinity);
  expect(workIn(svg('<g id="a"><use href="#b"/></g><g id="b"><use href="#a"/></g>'))).toBe(
    Infinity,
  );
  expect(workIn(svg('<pattern id="a"><rect fill="url(#a)"/></pattern>'))).toBe(Infinity);
  // To nothing at all, or to another file, which no picture loads: that is only one more.
  expect(workIn(svg('<use href="#a"/><use href="a.svg#b"/>'))).toBeLessThan(10);
});

test('effects, marks on each corner and what is only laid over cost what a browser takes', () => {
  using _ = aPage();
  const blurs = (many: number, more = '') =>
    `<filter id="f" ${more}>${'<feGaussianBlur/>'.repeat(many)}</filter><rect filter="url(#f)"/>`;
  expect(isRefused(blurs(20))).toBe(false);
  expect(isRefused(blurs(30, 'width="10100%" height="10100%"'))).toBe(true);
  const all = 'filterUnits="userSpaceOnUse" width="9000" height="9000"';
  expect(isRefused(blurs(30, all), 'viewBox="0 0 90 90"')).toBe(true);
  expect(isRefused(blurs(30, all), 'viewBox="0 0 9000 9000"')).toBe(false);
  expect(isRefused(blurs(30, all), 'width="9000" height="9000"')).toBe(false);
  expect(
    isRefused(`<filter id="f"><feOffset/></filter>${'<g filter="url(#f)"/>'.repeat(5000)}`),
  ).toBe(true);
  expect(isRefused('<g style="filter: blur(9px) blur(9px)"/>'.repeat(900))).toBe(true);
  const wide = '<filter id="f"><feMorphology radius="500"/></filter>';
  expect(isRefused(wide + '<rect filter="url(#f)"/>'.repeat(20))).toBe(true);
  const mark = `<marker id="m">${'<path/>'.repeat(100)}</marker>`;
  const line = `<path d="M0 0${'L1 1'.repeat(5000)}"/>`;
  // Handed down to the line from around it.
  expect(isRefused(`${mark}<g marker-mid="url(#m)">${line}</g>`)).toBe(true);
  expect(isRefused(`${mark}<g marker-end="url(#m)">${line}</g>`)).toBe(false);
  expect(isRefused(`<text>${'word '.repeat(1e6)}</text>`)).toBe(true);
  expect(isRefused(`<style>${'/* word */'.repeat(1e5)}</style>`)).toBe(false);
  expect(isRefused(`<style>${'a{}'.repeat(60_000)}</style>`)).toBe(true);
  expect(isRefused('<style><g/></style>')).toBe(true);
  // A browser looks through all of them for each.
  const names = (many: number) => Array.from({ length: many }, (_, at) => `a${at}=""`).join(' ');
  expect(isRefused(`<rect ${names(100)}/>`.repeat(100))).toBe(false);
  expect(isRefused(`<rect ${names(20_000)}/>`)).toBe(true);
  // Held against all that stands beside each.
  const many = '<rect/>'.repeat(20_000);
  expect(isRefused(`<style>rect { fill: red; }</style>${many}`)).toBe(false);
  expect(isRefused(`<style>rect[class~="b"] { fill: red; }</style>${many}`)).toBe(false);
  for (const beside of ['.b ~ rect', 'rect:has(~ .b)']) {
    expect(isRefused(`<style>${beside} { fill: red; }</style>${many}`)).toBe(true);
    expect(isRefused(`<style>${beside} { fill: red; }</style><rect/>`)).toBe(false);
  }
});

test('a name counts wherever it is said, and where it is hidden the drawing is refused', () => {
  using _ = aPage();
  const heavy = `<mask id="m">${'<rect/>'.repeat(1000)}</mask>`;
  const rects = '<rect class="a"/>'.repeat(200);
  const isBad = (css: string) => isRefused(`${heavy}<style>${css}</style><g>${rects}</g>`);
  expect(isBad('.b { mask: url(#m); }')).toBe(false);
  for (const css of [
    '.a { mask: url(#m); }',
    '@media all { .a { mask: url(#m); } }',
    '@keyframes k { to { mask: url(#m); } }',
    'g { --m: url(#m); }',
    'g { mask: var(--no, url(#m)); }',
    'g { m\\61sk: url(#m); }',
    'g:is(g) { mask: url(#m); }',
    '@import "data:text/css,x";',
    'g { mask: url(data:image/svg+xml,x); }',
    'g { mask: url("d\tata:image/s\tvg+xml,x"); }',
    'g { mask: url(d\\61ta:image/svg+xml,x); }',
    '@import url("data:text/c\tss,x");',
  ]) {
    expect([css, isBad(css)]).toEqual([css, true]);
  }
  const later = (more: string) =>
    isRefused(
      `${nested(
        (id, all) => `<g id="${id}">${all}</g>`,
        () => '<g/>',
      )}${more}`,
    );
  expect(later('<use><set attributeName="href" to="#a8"/></use>')).toBe(false);
  const group = nested(
    (id, all) => `<g id="${id}">${all}</g>`,
    (id) => `<use><set attributeName="xlink:href" to="#${id}"/></use>`,
  );
  expect(isRefused(group)).toBe(true);
  expect(isRefused(`<use id="u"/><animate href="#u" attributeName="class" to="b"/>`)).toBe(true);
  expect(isRefused(`<image srcset="a.png, data:image/svg+xml,x"/>`)).toBe(true);
  expect(workIn(`<?xml-stylesheet href="data:text/css,x"?>${svg('')}`)).toBe(Infinity);
  expect(workIn(`<?xml-stylesheet href="da\tta:text/css,x"?>${svg('')}`)).toBe(Infinity);
  expect(workIn(`<?xml-stylesheet href="style.css"?>${svg('')}`)).toBeLessThan(10);
  const font = '@font-face { font-family: "\\5FAE"; src: url(data:font/woff2;base64,AA); }';
  expect(isBad(`${font} .b::before { content: "\\201C"; }`)).toBe(false);
});

test('one that is too long to be read is not read, and a broken one is left to the browser', () => {
  using _ = aPage({
    DOMParser: class {
      constructor() {
        expect.unreachable('it was read');
      }
    },
  });
  expect(workIn(svg('<g/>'.repeat(500_000)))).toBe(Infinity);
  expect(workIn(svg('<g>'.repeat(300) + '</g>'.repeat(300)))).toBe(Infinity);
  using __ = aPage();
  expect(isRefused('<image href="data:image/svg+xml;base64,%"/>')).toBe(false);
});
