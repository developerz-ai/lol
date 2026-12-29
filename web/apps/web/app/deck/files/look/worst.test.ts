// Each reader of a file with megabytes of the letters that are worst for it. A pattern that takes the
// square of their number, or doubles with each, would not come back: so it is few of them at first.
import { expect, test } from '@ultimat3/testing';
import {
  BINARY,
  BOOLEAN,
  INT32,
  int32,
  parquetOf,
} from '../../../../../../packages/relay/dev/samples/parquet';
import { stopwatch } from '../../../../test/stopwatch';
import { asSeen } from '../../parts/from-relay';
import { joined, rowsIn, shownName, top } from './archive/folders';
import { turns } from './archive/tape';
import { recordsIn } from './archive/tar';
import { dataIn, dataType, isAlike } from './data';
import { createdBy, MOST_SQL } from './database/create';
import { aboutOf } from './font/about';
import { tablesOf } from './font/tables';
import { widthsOf } from './grid/columns';
import { brief } from './grid/text';
import { isHidden } from './image/hidden';
import { workIn } from './image/work';
import { leads, slugs } from './markdown/leads';
import { apart } from './notebook/apart';
import { bookIn, cellIn } from './notebook/book';
import { printed } from './notebook/print';
import { rowsIn as tableIn } from './notebook/rows';
import { isDeeper } from './scan';
import { csvBook } from './table/csv';
import { odsBook } from './table/ods';
import { parquetBook } from './table/parquet';
import { formatOf } from './table/xlsx/format';
import { readSheet } from './table/xlsx/sheet';
import { readLooks, readTexts } from './table/xlsx/words';
import { styleOf } from './testing/css';
import { aStage, t } from './testing/file';
import { aPage } from './testing/page';
import { isBounded } from './word/bounds';
import { plain, plainRules } from './word/sheet';
import { here, openZip } from './zip';

/** What a browser asks for: without it the part is refused before anybody reads it. */
const NAMES =
  'xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"';

const LENGTHS = [16, 24, 28, 1_000, 60_000];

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
    (text) => {
      const all = numbered(text);
      return [isBounded(`<w:p ${NAMES} ${all}/>`, 'a'), workIn(svg(`<g ${all}/>`))];
    },
    'a=""',
  ],
  'the end of a zip': [
    (text) =>
      openZip(here(Uint8Array.from(text, (sign) => sign.charCodeAt(0)))).catch(() => undefined),
    ...['PK\x05\x06', 'PK\x06\x07', 'P'],
  ],
};
/** They take more letters each, so a file of them is shorter: all of it would be minutes. */
const MORE: typeof READERS = {
  'a table as text': [
    async (text) => {
      for (const file of [text, `"${text}`, `1,"${text}\n"a`, `1,"\\"${text}a"`]) {
        const book = csvBook(aStage('/a.csv', { '/a.csv': file }).stage).catch(() => []);
        const table = await (await book)[0]?.open();
        await table?.rows(0, Math.min(table.size, 100));
      }
    },
    ...['"', '"\n', ',"\n', ',""\n', '"" ', ' ', ' "', '\n', ',;\n', ',', '1', 'a@', '\u00a0'],
    ...['\\', '\\\\', '\\"', '\\a', '\\\n'],
  ],
  'the names in an archive': [
    async (text) => {
      const named = [text, `${text}a`, `${text}b`].map((name) => ({ name, is: 'file' as const }));
      const rows = rowsIn(top(named)).map((row) => ('item' in row ? row : joined(row)));
      const records = await recordsIn(new TextEncoder().encode(text), turns());
      return [rows.map(({ name }) => shownName(name)), records];
    },
    ...['/', 'a/', '../', './', 'a', '1', '1a', 'é', ' ', '6 a=b\n', '9 path=\n', '9 ', '=', '\0'],
  ],
  'a font': [
    async (text) => {
      const body = Buffer.from(text, 'latin1');
      const bytesOf = (more: string) =>
        new Uint8Array(Buffer.concat([Buffer.from(more, 'latin1'), body]));
      const view = (more: string) => new DataView(bytesOf(more).buffer);
      for (const start of ['\0\x01\0\0\xff\xff', 'wOFF', 'wOF2\0\x01\0\0\0\0\0\0\xff\xff']) {
        await tablesOf(bytesOf(start)).catch(() => undefined);
      }
      // Each says that it has as much in it as it can say.
      const map = '\0\0\0\x01\0\x03\0\x0a\0\0\0\x0c';
      const [all, some] = [
        `${map}\0\x0c${'\0'.repeat(10)}\xff\xff\xff\xff`,
        `${map}\0\x04\0\0\0\0\xff\xfe`,
      ];
      const name = view('\0\0\xff\xff\0\x06');
      const fvar = view('\0\x01\0\0\0\x10\0\x02\0\x40\0\0');
      for (const cmap of [all, some, '\0\0\xff\xff'].map(view)) {
        aboutOf({ of: new Map(Object.entries({ cmap, name, fvar })) as never });
      }
    },
    ...['\0', '\xff', '\x80', '\0\x01', '\0\x03', '\0\0\xff\xff', '\0\x03\0\x01\x04\x09'],
  ],
  'a cell of a table': [
    // All of it is copied, some of it is drawn.
    (text) => [asSeen(text), brief(text), widthsOf([text], [[{ text }]])],
    ...['a', 'A', '\u200b', '\r\n', '\r', '\ud83d', '東'],
  ],
  'the statement of a table': [
    (text) => {
      // A longer one is not read at all, so there is room for what closes it.
      const own = text.slice(0, MOST_SQL / 2 - 100);
      const deep = own.split('(').length - own.split(')').length;
      const closed = `${own}${')'.repeat(Math.max(0, deep))}`;
      return [
        createdBy(`CREATE TABLE t (${own}`),
        createdBy(`CREATE TABLE t (a ${closed}, PRIMARY KEY (a))`),
        createdBy(`CREATE TABLE t (a, PRIMARY KEY (${closed})) WITHOUT ROWID`),
        createdBy(`CREATE TABLE t (a DEFAULT ${closed})`),
      ];
    },
    ...['a', 'a,', 'a ', '1', '1e+', '.', ' ', '"', '""', "'", '`', '[', ']', "x'", '--', '--\n'],
    ...['/*', '/**/', '(', '()', '((', 'PRIMARY (', 'PRIMARY KEY (', 'DEFAULT (', 'DEFAULT -'],
    ...['COLLATE (', 'AS (', 'CHECK (', 'GENERATED ', 'a COLLATE b,', 'CONSTRAINT a,'],
  ],
  'a sheet': [
    async (text) => {
      const still = <T>(work: Promise<T>): Promise<T> => work;
      const strings = `<sst><si><t>${text}</t></si></sst>`;
      const texts = await readTexts(strings, still).catch(() => ['none']);
      const shared = { texts, looks: [], is1904: false, still, t };
      // All cells of a page can name the one long text of a file.
      const named = `<row>${'<c t="s"><v>0</v></c>'.repeat(200)}</row>`.repeat(100);
      for (const rows of [
        `<row>${text}</row>`,
        named,
        `<row><c t="str"><v>${text}</v></c></row>`,
      ]) {
        const part = `<a><sheetData>${rows}</sheetData></a>`;
        const table = await readSheet(part, shared).catch(() => undefined);
        await table?.rows(0, Math.min(table.size, 100));
      }
      await readLooks(`<a><cellXfs>${text}</cellXfs></a>`, still, false).catch(() => undefined);
    },
    ...['<', '<c', '<c>', '<c/>', '<c><v>1</v></c>', '<c a="', '<c a="" ', '</c>', '<row/>', '<a:'],
    ...['<!--', '<!-- -->', '<![CDATA[', '<![CDATA[]]>', '<?', '&', '&#', '&amp;', '_x', '_x0041_'],
    ...[
      '<xf/>',
      ' ',
      '1',
      'a\u200b',
      ' a=""',
      '</row><mergeCell ref="A1:XFD9"/><row>',
      '</row><row r="1"><c><v>1</v></c>',
    ],
  ],
  'an OpenDocument sheet': [
    async (text) => {
      const [row, cell] = ['<table:table-row>', '<table:table-cell office:value-type="float"'];
      for (const inside of [
        text,
        `${row}${text}`,
        `${row}${cell} office:value="${text}"/></table:table-row>`,
        `${row}${cell}><text:p>${text}`,
        `${row}${cell}><text:p>${text}</text:p></table:table-cell></table:table-row>`,
      ]) {
        const sheet = `<table:table table:name="a">${inside}</table:table>`;
        const bytes = new TextEncoder().encode(`<office:spreadsheet>${sheet}</office:spreadsheet>`);
        const { length: size } = bytes;
        const entry = { name: 'content.xml', size, packed: 0, method: 0, isLocked: false };
        const { stage } = aStage('/a.ods', {});
        const zip = { entries: [{ ...entry, sum: 0, at: 0 }], more: false, isCut: false };
        const book = await odsBook(stage, { ...zip, unpack: async () => bytes }).catch(() => []);
        const table = await book[0]?.open().catch(() => undefined);
        await table?.rows(0, Math.min(table.size, 100));
      }
    },
    ...['<', '<a', '<a>', '<a/>', ' ', 'a', '&', '&amp;', '<!-- -->', '<table:table>', '<text:p/>'],
    ...[
      '<table:table-row table:number-rows-repeated="1048576"/>',
      '<table:table-row table:number-rows-repeated="1048576"><table:table-cell table:number-columns-repeated="16384"><text:p>a</text:p></table:table-cell></table:table-row>',
      '<table:table-cell table:number-columns-repeated="16384"><text:p>a</text:p></table:table-cell>',
      '<text:s text:c="999999999"/>',
      '<text:span/> ',
      '</table:table><table:table>',
      '<office:annotation/>',
    ],
  ],
  'a Parquet file': [
    async (text) => {
      const some = Uint8Array.from(text, (sign) => sign.charCodeAt(0));
      const tail = Uint8Array.of(...int32(some.length), ...new TextEncoder().encode('PAR1'));
      const column = { name: 'a', values: Array.from({ length: 8 }, () => int32(1)) };
      const foot = new Uint8Array(await new Blob([some, tail]).arrayBuffer());
      const files = [foot];
      for (const [type, encoding] of [
        [INT32, 0],
        [BINARY, 0],
        [BOOLEAN, 3],
        [INT32, 8],
      ] as const) {
        for (const codec of [0, 1, 2]) {
          files.push(parquetOf([{ ...column, type, codec, other: [encoding, some] }]));
        }
      }
      for (const file of files) {
        const { stage } = aStage('/a.parquet', { '/a.parquet': file });
        const book = await parquetBook(stage).catch(() => []);
        const table = await book[0]?.open().catch(() => undefined);
        await table?.rows(0, Math.min(table.size, 100));
      }
    },
    ...['\0', '\x01', '\x03', '\x15', '\x19', '\x1b', '\x1c', '\xff', '\xfe\xff\xff\xff\x07'],
    // Lists of structs, and structs with a list of these in them, each with nothing in it.
    ...['\x19\xfc\xff\xff\xff\x07', '\x29\xfc\xff\xff\xff\x07\0', '\x4c\x18\x01a\0', 'a'],
  ],
  'how a number is shown': [
    // Longer ones are not read.
    (text) => formatOf(text.slice(0, 255), false).show(-1234.5),
    ...[
      '0',
      '#,',
      ',',
      '0.',
      '0,.',
      '"',
      '[',
      '[h]',
      'm',
      'h:',
      '_',
      '\\',
      ';',
      '%',
      'E+0',
      '@',
      'g',
    ],
  ],
  'a notebook': [
    async (text) => {
      const file = Promise.resolve(`{"cells":[${text}`);
      await file.then(bookIn).catch(() => undefined);
      const outputs = [{ output_type: 'stream', text }, { data: { 'text/html': text } }];
      return [
        [...cellIn({ cell_type: 'code', source: text, outputs }).outputs],
        [40, Infinity].map((lines) => printed(text, lines, Infinity)),
        [text, `<table>${text}`, `<table><td>${text}`, `<table><td ${text}`].map(tableIn),
        apart(text, Infinity)?.back(text),
      ];
    },
    ...['\r', '\n', ' ', 'a\r', '\b\r', '\x1b', '\x1b[', '\x1b[0m\r', '\x1b]', '\x1b]0;', '\x9b1 '],
    ...[
      '<',
      '<a',
      '<a "',
      '<a b="',
      '<!--',
      '<td>',
      '<tr>',
      '<table>',
      '<style>',
      '</',
      '&',
      '&#1',
    ],
    ...[
      'colspan',
      'colspan=1 ',
      '$',
      '$$',
      '$a ',
      '$a',
      '$\\$',
      '\\',
      '$a\n',
      '](data:image/',
      '](',
    ],
  ],
};

const MB = 1024 * 1024;
/** Each takes some tenths of its time, the stand-in for the page's parser most of it. */
for (const { readers, longest, mostMs } of [
  { readers: READERS, longest: 8 * MB, mostMs: 10_000 },
  { readers: MORE, longest: 2 * MB, mostMs: 5_000 },
])
  for (const [name, [read, ...letters]] of Object.entries(readers)) {
    test(
      `${name} is read once, whatever it is full of`,
      async () => {
        using _ = aPage(name === 'a part of a Word file' ? {} : { CSSStyleSheet: OneRule });
        OneRule.rule = {};
        for (const letter of letters) {
          for (const length of [...LENGTHS, longest]) {
            const text = letter.repeat(Math.ceil(length / letter.length));
            const spent = stopwatch();
            await read(text);
            const took = Math.round(spent());
            if (took > mostMs)
              expect.unreachable(`${length} of ${JSON.stringify(letter)}: ${took} ms`);
          }
        }
      },
      { timeoutMs: 240_000 },
    );
  }
