import { expect, test } from '@ultimat3/testing';
import { styleOf } from '../testing/css';
import { aPage } from '../testing/page';
import { plain, plainRules } from './sheet';

test('the rules of a file are for its own pages, and for nothing around them', () => {
  using _ = aPage();
  // A font with this name, as the library writes it: it closes the rule and goes on with its own.
  const name =
    'x;} :host{position:fixed !important;contain:none !important;inset:0 !important} a{b:c';
  expect(plainRules(`.docx {\r\n  --docx-majorHAnsi-font: ${name};\r\n}`)).toBe(
    '.docx { --docx-majorHAnsi-font: x; }\na { b: c; }',
  );
  for (const rule of [
    ':host-context(body) p { color: red; }',
    ':root { color: red; }',
    '::slotted(*) { color: red; }',
    '* { color: red; }',
    '.docx:has(a) { color: red; }',
    '@import "https://example.com/a.css";',
    '@font-face { font-family: a; src: url(https://example.com/a.woff); }',
    '@media all { .docx { color: red; } }',
  ]) {
    expect(plainRules(rule)).toBe('');
  }
  const kept = [
    '.docx-wrapper>section.docx { margin: 0; }',
    '.docx p, p.docx_überschrift-1 { font-size: 20pt; }',
    'p.docx-num-1-0:before { content: "\\9"; counter-increment: docx-num-1-0; }',
  ].join('\n');
  expect(plainRules(kept)).toBe(kept);
});

test('no address is loaded for it and nothing stays in its place while it is scrolled', () => {
  const told = (css: string) => plain(styleOf(css) as never);
  for (const css of [
    'background-image: url(https://example.com/a.png)',
    'background-image: -webkit-image-set("https://example.com/a.png" 1x)',
    '--a: u\\72l(https://example.com/a.png)',
    'background-image: var(--a, u\\72l(https://example.com/a.png))',
    'content: var(--a) u\\72l(https://example.com/a.png)',
    'background-image: url("data:image/svg+xml;base64,PHN2Zz4=")',
    '--docx-rid1: url(data:image/s\tvg+xml;base64,PHN2Zz4=)',
    "--a: url('https://example.com/a.png')",
    "--a: url( 'data:image/svg+xml;base64,PHN2Zz4=' )",
    "--a: url('data:image/png,a') url(https://example.com/a.png)",
    'background-image: url("data:image/svg\t+xml;base64,PHN2Zz4=")',
    'background-image: url("d\tata:text/html,a")',
    // What stands between quotes is only words, and what follows them is not.
    'content: "\\"" url(https://example.com/a.png) "x"',
    '--a: /* " */ url(https://example.com/a.png) /* " */',
    'position: fixed',
    'position: sticky',
    'position: var(--a)',
  ]) {
    expect(told(css)).toBe('');
  }
  // A picture of the file itself, for the sign of a list.
  for (const own of [
    '--docx-rid1: url(data:image/png;base64,AA==);',
    '--docx-rid1: url( "data:image/png;base64,AA==" );',
    "--docx-rid1: url('data:image/png;base64,AA==');",
  ]) {
    expect(told(own)).toBe(own);
  }
  expect(told('position: relative; color: red')).toBe('position: relative; color: red;');
  expect(told('content: "url(" counter(a)')).toBe('content: "url(" counter(a);');
});

test('a font that is not here is another one of its kind', () => {
  const font = (name: string) => plain(styleOf(`font-family: ${name}`) as never);
  expect(['Calibri', 'Cambria', 'Courier New', 'Curlz MT'].map(font)).toEqual([
    'font-family: Calibri, sans-serif;',
    'font-family: Cambria, serif;',
    'font-family: Courier New, monospace;',
    'font-family: Curlz MT, sans-serif;',
  ]);
});
