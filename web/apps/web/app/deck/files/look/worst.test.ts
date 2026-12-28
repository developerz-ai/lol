// Each reader of a file with megabytes of the letters that are worst for it. A pattern that takes the
// square of their number, or doubles with each, would not come back: so it is few of them at first.
import { expect, test } from '@ultimat3/testing';
import { dataIn, dataType, isAlike } from './data';
import { isHidden } from './image/hidden';
import { workIn } from './image/work';
import { leads, slugs } from './markdown/leads';
import { isDeeper } from './scan';
import { styleOf } from './testing/css';
import { aPage } from './testing/page';
import { isBounded } from './word/bounds';
import { plain, plainRules } from './word/sheet';
import { here, openZip } from './zip';

/** What a browser asks for: without it the part is refused before anybody reads it. */
const NAMES =
  'xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"';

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

/** As deep as a browser goes. */
const nested = (name: string, inside: string): string =>
  `<${name}>`.repeat(1000) + inside + `</${name}>`.repeat(1000);
/** Each has its own name, or it is no XML. */
const numbered = (text: string): string => {
  let at = 0;
  const name = (): string => {
    at += 1;
    return `${at}=`;
  };
  return text.replaceAll('=', name).replaceAll('"a', '" a');
};

const orBroken = (address: string): unknown => {
  try {
    return dataIn(address);
  } catch {
    return undefined;
  }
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
    (text) => [
      ...[text, `data:${text}`, `data:${text},`, `data:${text}a,`, `${text}a,`].map(dataType),
      isAlike(`data:${text}a,${text}`),
    ],
    ...['data:', ' ', ';', '; ', '%', ',', '#', '\t', 'a\t', ';base64', '\0', 'a '],
  ],
  'what an address holds': [
    (text) => [
      dataIn(`data:,${text}`),
      dataIn(`data:,${text}a`),
      orBroken(`data:;base64,${text}QQ`),
    ],
    ...['%', '%41', 'a', '\t', 'é', ' ', '#', 'a ', '%4\t1'],
  ],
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
    (text) => isBounded(`<w:p ${NAMES}><w:rFonts w:ascii="${text}"/><w:t>${text}</w:t></w:p>`, 'a'),
    ...['a', ' ', '='],
  ],
  'a link': [(text) => leads('/a/b.md', text), '/', '../', '#', '?', 'a', '.', '\n', ' '],
  'a heading': [slugs(), 'a', ' ', '!', '-', '\u00a0'],
  'how deep it is': [
    (text) => [isDeeper(`<a>${text}`, Infinity), isDeeper(`<!DOCTYPE a [${text}`, Infinity)],
    ...[
      '<',
      '<a ',
      '<a>',
      '<a/>',
      '</',
      '<!--',
      '<!-- -->',
      '<![CDATA[',
      '<?',
      '<!',
      '<a b="',
      "<a b='\"' ",
    ],
  ],
  'elements in each other': [
    (text) => isBounded(`<w:p ${NAMES}>${nested('posOffset', text)}</w:p>`, 'a'),
    ...['<a/>', '<wp:posOffset/>', '<w:r a="" b="" c="" d=""/>'],
  ],
  'styles in each other': [(text) => workIn(svg(nested('style', text))), '<g/>', '<style/>'],
  'attributes of an element': [
    (text) => [
      isBounded(`<w:p ${NAMES} ${numbered(text)}/>`, 'a'),
      workIn(svg(`<g ${numbered(text)}/>`)),
    ],
    'a=""',
  ],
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
