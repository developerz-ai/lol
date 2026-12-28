// Each reader of a file with megabytes of the letters that are worst for it. A pattern that takes the
// square of their number, or doubles with each, would not come back: so it is few of them at first.
import { expect, test } from '@ultimat3/testing';
import { dataIn, dataType } from './data';
import { isHidden } from './image/hidden';
import { workIn } from './image/work';
import { leads, slugs } from './markdown/leads';
import { styleOf } from './testing/css';
import { aPage } from './testing/page';
import { isBounded } from './word/bounds';
import { plain, plainRules } from './word/sheet';
import { here, openZip } from './zip';

const LENGTHS = [16, 24, 28, 1_000, 60_000, 8 * 1024 * 1024];
/** Of a machine that has other work as well; each takes some tenths of it. */
const MOST_MS = 4_000;

const svg = (inside: string, more = ''): string => `<svg ${more}>${inside}</svg>`;
/** A style with this one value, as a browser hands it on. */
const saying = (name: string, value: string): CSSStyleDeclaration =>
  Object.assign([name], { getPropertyValue: () => value }) as never;
/** With one rule, whatever stands in it: the parser is the browser's. */
class OneRule {
  static rule: object = {};
  readonly cssRules = [OneRule.rule];
  replaceSync(): void {}
}
const underRule = (selectorText: string): string => {
  OneRule.rule = { selectorText, style: styleOf('color: red') };
  return plainRules('');
};

const READERS: Readonly<Record<string, readonly [(text: string) => unknown, ...string[]]>> = {
  'the CSS of a drawing': [
    isHidden,
    ...['data:', 'data:,', 'data:image/png,', 'data:font/a;', 'url(', 'url(;', 'var(', '--', '-'],
    ...[
      '\\',
      '\\;',
      'content:"\\1"',
      '@import ',
      '@import url( ',
      '@import "https:";',
      ' ',
      ';',
      '(',
    ],
  ],
  'a style sheet in a drawing': [
    (text) => workIn(svg(`<style>${text}</style>`)),
    ' ',
    'a{',
    'url(',
  ],
  'the elements of a drawing': [(text) => workIn(svg(text)), '<a/>', '<a></a>', ' '],
  'the words of a drawing': [(text) => workIn(svg(`<text>${text}</text>`)), 'a', ' '],
  'a path': [(text) => workIn(svg(`<path d="${text}"/>`)), '1', '.', '1 ', '1.', '.1', '-'],
  'a name in a drawing': [
    (text) => workIn(svg(`<use href="${text}"/><rect fill="${text}" style="mask: ${text}"/>`)),
    ...['#', 'data:', '%', ',', 'url(#a)', 'url(', ' ', 'blur(1px) '],
  ],
  'a movement': [
    (text) => workIn(svg(`<use><set attributeName="href" values="${text}" to="${text}"/></use>`)),
    ...[';', '#a;', 'url(#a);', 'data:,'],
  ],
  'the measure of a drawing': [
    (text) => {
      const blur = '<filter id="f"><feBlend/></filter><rect filter="url(#f)"/>';
      return workIn(svg(blur.repeat(100), `viewBox="${text}" width="${text}"`));
    },
    ...[' ', ',', '1 '],
  ],
  'an address': [
    (text) => [dataType(text), dataType(`data:${text},`)],
    'data:',
    ' ',
    ';',
    '%',
    ',',
  ],
  'what an address holds': [(text) => dataIn(`data:,${text}`), '%', '%41', 'a', '\t', 'é'],
  'a value in a Word file': [
    (text) => [
      plain(saying('--a', text)),
      plain(saying('background-image', `"${text}"`)),
      plain(saying('content', `url(${text}`)),
    ],
    ...[
      'url(',
      'url("',
      '"',
      "'",
      ' ',
      'url( ',
      '\\"',
      '"\'',
      'url(data:image/png,a)',
      'image-set(',
    ],
  ],
  'a rule in a Word file': [
    (text) => underRule(`.docx_${text}:hover`),
    'a',
    '\u00a0',
    ' ',
    ',',
    ':',
  ],
  'a part of a Word file': [
    (text) => isBounded(`<w:p><w:rFonts w:ascii="${text}"/><w:t>${text}</w:t></w:p>`),
    ...['a', ' ', '='],
  ],
  'a link': [(text) => leads('/a/b.md', text), '/', '../', '#', '?', 'a', '.', '\n', ' '],
  'a heading': [slugs(), 'a', ' ', '!', '-', '\u00a0'],
  'the end of a zip': [
    (text) =>
      openZip(here(Uint8Array.from(text, (sign) => sign.charCodeAt(0)))).catch(() => undefined),
    ...['PK\x05\x06', 'PK\x06\x07', 'P'],
  ],
};

for (const [name, [read, ...letters]] of Object.entries(READERS)) {
  test(
    `${name} is read once, whatever it is full of`,
    async () => {
      using _ = aPage(name === 'a part of a Word file' ? {} : { CSSStyleSheet: OneRule });
      OneRule.rule = {};
      for (const letter of letters) {
        for (const length of LENGTHS) {
          const text = letter.repeat(Math.ceil(length / letter.length));
          const began = performance.now();
          await read(text);
          const took = Math.round(performance.now() - began);
          if (took > MOST_MS)
            expect.unreachable(`${length} of ${JSON.stringify(letter)}: ${took} ms`);
        }
      }
    },
    { timeoutMs: 240_000 },
  );
}
