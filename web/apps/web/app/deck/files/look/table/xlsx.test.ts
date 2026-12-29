import { expect, test } from '@ultimat3/testing';
import { markup } from '../../../../../../../packages/relay/dev/samples/hostile';
import { budget } from '../../../../../../../packages/relay/dev/samples/office';
import { zip } from '../../../../../../../packages/relay/dev/samples/packed';
import { stopwatch } from '../../../../../test/stopwatch';
import { toldIn } from '../errors';
import type { Table } from '../grid/book';
import { aStage, t } from '../testing/file';
import { openZip, zipOf } from '../zip';
import { MOST_CELLS } from './cells';
import { xlsxBook } from './xlsx';
import { readSheet } from './xlsx/sheet';
import { type Look, readLooks } from './xlsx/words';

const R = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
const STRICT = 'http://purl.oclc.org/ooxml/officeDocument/relationships';

interface Parts {
  readonly [name: string]: string;
}
const relations = (all: Readonly<Record<string, readonly [kind: string, target: string]>>) =>
  `<Relationships>${Object.entries(all)
    .map(([id, [kind, target]]) => `<Relationship Id="${id}" Type="${kind}" Target="${target}"/>`)
    .join('')}</Relationships>`;
const sheet = (rows: string, after = ''): string =>
  `<?xml version="1.0"?>\n<worksheet><cols><col min="1"/></cols><sheetData>${rows}</sheetData>${after}</worksheet>`;

/** A file with one sheet, as the smallest program writes it; `more` takes the place of its parts. */
const partsOf = (rows: string, more: Parts = {}, after = ''): Parts => ({
  '_rels/.rels': relations({ a: [`${R}/officeDocument`, 'xl/workbook.xml'] }),
  'xl/workbook.xml': '<workbook><sheets><sheet name="One" r:id="s1"/></sheets></workbook>',
  'xl/_rels/workbook.xml.rels': relations({
    s1: [`${R}/worksheet`, 'worksheets/sheet1.xml'],
    b: [`${R}/sharedStrings`, 'sharedStrings.xml'],
    c: [`${R}/styles`, 'styles.xml'],
  }),
  'xl/sharedStrings.xml':
    '<sst><si><t>first</t></si><si><r><rPr><b/></rPr><t xml:space="preserve">rich </t></r><r><t>text</t></r><rPh sb="0" eb="1"><t>aloud</t></rPh></si><si/></sst>',
  'xl/styles.xml': `<styleSheet><numFmts><numFmt numFmtId="164" formatCode="0.0&quot; kg&quot;"/></numFmts>
    <cellStyleXfs><xf numFmtId="9"/></cellStyleXfs>
    <cellXfs><xf numFmtId="0"/><xf numFmtId="14"/><xf numFmtId="164"/><xf numFmtId="49"/></cellXfs>
    <dxfs><dxf><numFmt numFmtId="164" formatCode="0%"/></dxf></dxfs></styleSheet>`,
  'xl/worksheets/sheet1.xml': sheet(rows, after),
  ...more,
});
const bookOf = async (file: Uint8Array) => {
  const { stage } = aStage('/a.xlsx', { '/a.xlsx': file });
  return xlsxBook(stage, await openZip(stage.source));
};
const open = async (parts: Parts): Promise<Table> => {
  const [leaf] = await bookOf(zip(parts));
  if (leaf === undefined) return expect.unreachable('it has a sheet');
  return leaf.open();
};
const why = (work: Promise<unknown>) =>
  work.then(
    () => 'it was read',
    // Whatever else is thrown would be told as broken as well.
    (error: Error & { code?: string }) =>
      error.code === 'X_LOL_NOT_SHOWN' ? toldIn(error).reason : String(error),
  );
const rowsOf = async (table: Table): Promise<string[][]> =>
  (await table.rows(0, table.size)).map((row) => row.map(({ text }) => text));
const read = async (rows: string, more?: Parts, after?: string) =>
  rowsOf(await open(partsOf(rows, more, after)));

test('what is no such file is refused, whichever part of it is missing or cut', async () => {
  const good = partsOf('<row><c><v>1</v></c></row>');
  expect(await why(open(good))).toBe('it was read');
  expect(await why(bookOf(new TextEncoder().encode('PK\x03\x04 and no more')))).toBe('broken');
  for (const name of Object.keys(good)) {
    const { [name]: part = '', ...others } = good;
    expect([name, await why(open(others))]).toEqual([name, 'broken']);
    expect([name, await why(open({ ...good, [name]: part.slice(0, -4) }))]).toEqual([
      name,
      'broken',
    ]);
    const declared = `<!DOCTYPE a [<!ENTITY b "c">]>${part.replace(/^<\?.*\?>/, '')}`;
    expect([name, await why(open({ ...good, [name]: declared }))]).toEqual([name, 'broken']);
  }
  for (const part of [
    ...['<workbook><sheets/></workbook>', '<document/>'],
    // Nobody says where this one is; and of a chart there is nothing to show.
    '<workbook><sheets><sheet name="a" r:id="x"/></sheets></workbook>',
    '<workbook><sheets><sheet name="a" r:id="b"/></sheets></workbook>',
  ]) {
    expect([part, await why(open({ ...good, 'xl/workbook.xml': part }))]).toEqual([part, 'broken']);
  }
  expect(await why(open({ ...good, '_rels/.rels': '<Relationships/>' }))).toBe('broken');
});

test('what is too much is not unpacked, or not read to its end', async () => {
  const good = partsOf('');
  // It is one megabyte of zeros packed, and says itself how much it is.
  const long = ' '.repeat(17 * 1024 * 1024);
  expect(await why(open({ ...good, 'xl/styles.xml': `<a>${long}</a>` }))).toBe('tooLong');
  const lies = zip({ ...good, 'xl/styles.xml': `<a>${long}</a>` });
  const list = new DataView(lies.buffer, lies.byteOffset);
  for (let at = 0; at < lies.length - 46; at += 1) {
    if (list.getUint32(at, true) === 0x02014b50) list.setUint32(at + 24, 1, true);
  }
  expect(await why(bookOf(lies))).toBe('tooBig');
  const stored = Object.entries({ ...good, 'xl/styles.xml': 'a'.repeat(33 * 1024 * 1024) });
  const encoder = new TextEncoder();
  const loose = zipOf(stored.map(([name, part]) => [name, encoder.encode(part)] as const));
  expect(await why(bookOf(loose))).toBe('tooBig');

  const sheets = '<sheet name="a" r:id="s1"/>'.repeat(1001);
  const many = { 'xl/workbook.xml': `<workbook><sheets>${sheets}</sheets></workbook>` };
  expect(await why(open({ ...good, ...many }))).toBe('tooLong');
  const looks = `<a><cellXfs>${'<xf/>'.repeat(65_536)}</cellXfs></a>`;
  expect(await why(open({ ...good, 'xl/styles.xml': looks }))).toBe('tooLong');
  const texts = `<a>${'<si/>'.repeat(2_000_001)}</a>`;
  expect(await why(open({ ...good, 'xl/sharedStrings.xml': texts }))).toBe('tooLong');
  // Areas that lie on each other: each of them goes through all the rows.
  const merged = '<mergeCells>'.concat(
    '<mergeCell ref="A1:B1048576"/>'.repeat(20),
    '</mergeCells>',
  );
  expect(await why(read('<row><c><v>1</v></c></row>', {}, merged))).toBe('tooLong');
});

test('of more cells than are kept the first rows are there, each of them whole', async () => {
  const row = `<row>${'<c><v>1</v></c>'.repeat(7)}</row>`;
  const table = await readSheet(sheet(row.repeat(Math.ceil(MOST_CELLS / 7) + 5)), {
    ...{ texts: [], looks: [], is1904: false, t },
    still: (work) => work,
  });
  const size = Math.floor(MOST_CELLS / 7);
  expect([table.size, table.more, table.columns.length]).toEqual([size, true, 7]);
  expect((await table.rows(size - 1, size)).map((cells) => cells.length)).toEqual([7]);
});

test('each kind of cell is read as it is meant', async () => {
  const table = await open(
    partsOf(`<row r="1">
      <c r="A1" t="s"><v>0</v></c><c r="B1" t="s"><v>1</v></c><c r="C1" t="s"><v>2</v></c>
      <c r="D1" t="inlineStr"><is><t>in </t><r><t>line &lt;b&gt;</t></r><rPh><t>aloud</t></rPh></is></c>
      <c r="E1" t="str"><f>A1&amp;"x"</f><v>first_x000D_x_x005F_x0041_</v></c>
      <c r="F1" t="b"><v>1</v></c><c r="G1" t="b"><v>0</v></c>
      <c r="H1" t="e"><f>1/0</f><v>#DIV/0!</v></c>
      <c r="I1"><f>0.1+0.2</f><v>0.30000000000000004</v></c>
      <c r="J1" s="1"><v>45296</v></c><c r="K1" s="2" t="n"><v>1.25</v></c>
      <c r="L1" s="3"><v>42</v></c><c r="M1" t="d" s="1"><v>2024-01-05T10:00:00</v></c>
      <c r="N1" t="d"><v>2024-01-05</v></c><c r="O1"><v>many</v></c>
    </row>`),
  );
  const [cells = []] = await table.rows(0, 1);
  const number = (text: string) => ({ text, is: 'number' });
  expect(cells).toEqual([
    ...[{ text: 'first' }, { text: 'rich text' }, { text: '' }, { text: 'in line <b>' }],
    ...[{ text: 'first\nx_x0041_' }, { text: 'TRUE' }, { text: 'FALSE' }, { text: '#DIV/0!' }],
    ...[number('0.3'), number('2024-01-05'), number('1.3 kg'), { text: '42' }],
    ...[number('2024-01-05'), { text: '2024-01-05' }, { text: 'many' }],
  ] as typeof cells);
  expect(table).toMatchObject({ more: false, size: 1, columns: [...'ABCDEFGHIJKLMNO'] });
  expect(table.note).toBeUndefined();
});

test('a text of a cell is no longer than Excel lets it be, and has no sign that is not seen', async () => {
  const text = `\u202e_x001B_[2J${'a'.repeat(40_000)}`;
  const [[cell = ''] = []] = await read(`<row><c t="str"><v>${text}</v></c></row>`);
  expect([cell.slice(0, 4), cell.length < 32_767, cell.at(-1)]).toEqual(['[2Ja', true, '…']);
});

test('the length of a text is that of its letters, however they are written', async () => {
  const most = 32_767;
  const shown = async (text: string): Promise<string> => {
    const texts = { 'xl/sharedStrings.xml': `<sst><si><t>${text}</t></si></sst>` };
    const cells = `<row><c t="s"><v>0</v></c><c t="str"><v>${text}</v></c></row>`;
    const [[cell = '', same] = []] = await read(cells, texts);
    expect(same === cell).toBe(true);
    return cell;
  };
  expect(await shown(`${'a_x000D_'.repeat(5000)}end`)).toBe(`${'a\n'.repeat(5000)}end`);
  // Each in the longest way there is, and one more than there may be.
  for (const [written, letter] of [
    ['b', 'b'],
    ['_x0062_', 'b'],
    ['&#x00000062;', 'b'],
    [[...'_x0062_'].map((sign) => `&#x000000${sign.charCodeAt(0).toString(16)};`).join(''), 'b'],
  ] as const) {
    expect((await shown(written.repeat(most))) === letter.repeat(most)).toBe(true);
    const cut = await shown(written.repeat(most + 1));
    expect(cut === `${letter.repeat(most)}…`).toBe(true);
    // Many more, and none of the signs it is written with is left over.
    expect((await shown(written.repeat(3 * most))) === cut).toBe(true);
    expect((await shown(`c${written.repeat(3 * most)}`)) === `c${letter.repeat(most - 1)}…`).toBe(
      true,
    );
  }
  // Nor is one of two halves of a letter.
  expect((await shown(`a${'😀'.repeat(most)}`)).slice(-3)).toBe('😀…');
  expect((await shown('😀'.repeat(most))).slice(-3)).toBe('😀…');
});

test('what of a sheet cannot be read is said, and the rest of it stays', async () => {
  const table = await open(
    partsOf(`<row r="1"><c r="A1"><v>1</v></c><c r="B1" t="s"><v>99</v></c><c r="C1" t="s"><v>x</v></c>
      <c r="D1" t="s"><v>0</v></c><c r="A-1"><v>2</v></c><c r="7"><v>2</v></c><c r="XFE1"><v>2</v></c>
      <c r="A1048577"><v>2</v></c></row>
      <row r="2"><c><v>3</v></c></row><row r="2"><c><v>4</v></c><c><v>5</v></c></row>
      <row r="none"><c><v>6</v></c></row><row r="7"/>`),
  );
  expect(await table.rows(0, table.size)).toEqual([
    [
      { text: '1', is: 'number' },
      { text: '', is: 'none' },
      { text: '', is: 'none' },
      { text: 'first' },
    ],
    [{ text: '3', is: 'number' }],
  ]);
  expect(table.note).toBe(t('look.grid.unread', { many: '9' }));
  // A look that is not there: the plain number, and nothing is lost.
  const plain = await open(
    partsOf('<row><c s="4"><v>45296</v></c><c s="65537"><v>5</v></c></row>'),
  );
  expect([await rowsOf(plain), plain.note]).toEqual([[['45296', '5']], undefined]);
});

test('a row stands where it says, and a cell that says another one is not read', async () => {
  const unread = (many: number) => t('look.grid.unread', { many: String(many) });
  const both = async (rows: string) => {
    const table = await open(partsOf(rows));
    return [await rowsOf(table), table.note];
  };
  const cell = (name: string, value: number) => `<c r="${name}"><v>${value}</v></c>`;
  expect(await both(`<row r="1">${cell('A1', 1)}${cell('B2', 2)}${cell('C1', 3)}</row>`)).toEqual([
    [['1', '', '3']],
    unread(1),
  ]);
  // The first of them, and those that follow it without a name: nobody knows where they stand.
  const first = `<row r="1">${cell('A2', 1)}<c><v>2</v></c>${cell('C1', 3)}</row>`;
  expect(await both(`${first}<row r="2">${cell('A2', 4)}</row>`)).toEqual([
    [['', '', '3'], ['4']],
    unread(2),
  ]);
  // An empty one is no loss.
  expect(await both(`<row r="1">${cell('A1', 1)}<c r="B2"/></row>`)).toEqual([[['1']], undefined]);
  // Of a row without a number the first name says where it is, and the others are held to it.
  const none = `<row><c><v>1</v></c>${cell('B3', 2)}${cell('C4', 3)}${cell('D3', 4)}</row>`;
  expect(await both(`${none}<row>${cell('A9999999', 5)}${cell('A4', 6)}</row>`)).toEqual([
    [[], [], ['1', '2', '', '4'], ['6']],
    unread(2),
  ]);
  // No row is where a cell says that can stand nowhere: behind the last column, or below the last row.
  for (const nowhere of ['XFE2', 'ZZZ2', 'A1048577']) {
    expect(await both(`<row>${cell(nowhere, 1)}${cell('A1', 2)}</row>`)).toEqual([
      [['2']],
      unread(1),
    ]);
  }
  // One that stands in no row is not a cell of the next one, nor of the last.
  const loose = `${cell('A5', 1)}<row r="1">${cell('A1', 2)}</row>${cell('B1', 3)}`;
  expect(await both(loose)).toEqual([[['2']], unread(2)]);
  // Of two in one place the first one stays, as of two rows.
  const twice = `<row r="1">${cell('B1', 1)}${cell('A1', 2)}${cell('B1', 3)}</row><row r="2">${cell('B2', 4)}</row>`;
  expect(await both(twice)).toEqual([
    [
      ['2', '1'],
      ['', '4'],
    ],
    unread(1),
  ]);
});

test('a number that no program has is shown as it is written', async () => {
  const rows = '<row><c><v>1.7976931348623157E308</v></c><c><v>-9.99999999999999E307</v></c></row>';
  expect(await read(rows)).toEqual([['1.7976931348623157E308', '-9.99999999999999E+307']]);
});

/** The longest that the page had to wait for its turn while this was done, in milliseconds. */
const heldBy = async (work: () => Promise<unknown>): Promise<number> => {
  let [since, longest] = [stopwatch(), 0];
  let isOver = false;
  const beat = (): void => {
    longest = Math.max(longest, since());
    since = stopwatch();
    if (!isOver) setTimeout(beat);
  };
  setTimeout(beat);
  await work();
  isOver = true;
  return Math.max(longest, since());
};
/** A tenth of it is usual. */
const MOST_HELD = 600;

test('a long text is made ready once, however many cells have it', async () => {
  const row = `<row>${'<c t="s"><v>0</v></c>'.repeat(200)}</row>`;
  for (const long of ['_x0041_'.repeat(4680), 'a\u200b'.repeat(16_383)]) {
    const texts = `<sst><si><t>${long}</t></si></sst>`;
    const table = await open(partsOf(row.repeat(100), { 'xl/sharedStrings.xml': texts }));
    const spent = stopwatch();
    const rows = await table.rows(0, 100);
    // For each cell anew it would be ten seconds, whoever has a turn between them.
    expect(spent()).toBeLessThan(MOST_HELD);
    expect(rows[99]?.[199]?.text).toMatch(/^[Aa]+$/);
  }
});

test('a pattern is read when a cell has it, and once; many of them leave the page its turn', async () => {
  const many = 50_000;
  const ids = Array.from({ length: many }, (_, at) => at + 200);
  const pattern = (id: number) => `[$-${id}]${'_a'.repeat(110)}0&quot; no. ${id}&quot;`;
  const styles = `<a><numFmts>${ids.map((id) => `<numFmt numFmtId="${id}" formatCode="${pattern(id)}"/>`).join('')}</numFmts>
    <cellXfs>${ids.map((id) => `<xf numFmtId="${id}"/>`).join('')}<xf numFmtId="200"/></cellXfs></a>`;
  let looks: readonly Look[] = [];
  const still = <T>(work: Promise<T>) => work;
  expect(
    await heldBy(async () => {
      looks = await readLooks(styles, still, false);
    }),
  ).toBeLessThan(MOST_HELD);
  expect(looks[0]?.()).toBe(looks[many]?.() as ReturnType<Look>);

  const cells = (row: number) =>
    Array.from({ length: 200 }, (_, at) => `<c s="${row * 200 + at}"><v>7</v></c>`).join('');
  const rows = Array.from({ length: 100 }, (_, row) => `<row>${cells(row)}</row>`).join('');
  const table = await readSheet(sheet(rows), { texts: [], looks, is1904: false, still, t });
  let shown: Awaited<ReturnType<Table['rows']>> = [];
  expect(
    await heldBy(async () => {
      shown = await table.rows(0, 100);
    }),
  ).toBeLessThan(MOST_HELD);
  expect(shown[99]?.[199]).toEqual({ text: '7 no. 20199', is: 'number' });
});

test('a cell of nothing but blanks has no number, and one of a text its blanks', async () => {
  const rows = `<row><c><v>1</v></c><c><v> </v></c><c t="s"><v> </v></c><c t="str"><v> </v></c>
    <c t="str"><v>\u200b</v></c><c><v>\n5 </v></c></row>`;
  expect(await read(rows)).toEqual([['1', '', '', ' ', '', '5']]);
});

test('formulas that nobody has worked out are said, not shown as empty cells', async () => {
  const table = await open(
    partsOf(`<row><c><f>A2+1</f><v></v></c><c><f>A2+2</f></c><c><v>5</v></c>
      <c t="str"><f>""</f><v></v></c><c s="1"/></row>`),
  );
  expect(await rowsOf(table)).toEqual([['', '', '5']]);
  expect(table.note).toBe(t('look.grid.unsolved', { many: '2' }));
  const both = await open(partsOf('<row><c t="s"><v>9</v></c><c><f>1</f></c></row>'));
  expect(both.note).toBe(
    `${t('look.grid.unread', { many: '1' })} ${t('look.grid.unsolved', { many: '1' })}`,
  );
});

test('rows and columns stand where they are, up to the last cell with something in it', async () => {
  const empty =
    '<row r="1048576" s="1"><c r="A1048576" s="1"/><c r="XFD1048576" t="s"><v>2</v></c></row>';
  const table = await open(
    partsOf(`<row r="2"><c r="B2"><v>1</v></c><c r="aa2"><v>2</v></c></row>
      <row r="5"><c><v>3</v></c><c r="D5"><v>4</v></c><c><v>5</v></c></row>${empty}`),
  );
  expect([table.size, table.columns.length]).toEqual([5, 27]);
  expect(table.columns.slice(24)).toEqual(['Y', 'Z', 'AA']);
  const rows = await rowsOf(table);
  expect(rows.map((row) => row.length)).toEqual([0, 27, 0, 0, 5]);
  expect([rows[1]?.[1], rows[1]?.[26], rows[4]]).toEqual(['1', '2', ['3', '', '', '4', '5']]);
  expect(await table.rows(4, 5)).toHaveLength(1);

  const last = await open(partsOf('<row r="1048576"><c r="XFD1048576"><v>1</v></c></row>'));
  expect([last.size, last.columns.length, last.columns.at(-1)]).toEqual([1_048_576, 16_384, 'XFD']);
  const none = await open(partsOf(empty));
  expect(none).toMatchObject({ size: 0, columns: [], more: false });
  expect(await none.rows(0, 0)).toEqual([]);
});

test('a file that leaves out where its cells stand has them one after the other', async () => {
  const rows =
    '<x:row><x:c><x:v>1</x:v></x:c><x:c t="inlineStr"><x:is><x:t>a</x:t></x:is></x:c></x:row><x:row/><x:row><x:c/><x:c><x:v>2</x:v></x:c></x:row>';
  const part = `<x:worksheet xmlns:x="x"><x:sheetData>${rows}</x:sheetData></x:worksheet>`;
  expect(await read('', { 'xl/worksheets/sheet1.xml': part })).toEqual([['1', 'a'], [], ['', '2']]);
  // Where a row says nothing its cells do.
  expect(await read('<row><c r="A3"><v>1</v></c></row><row><c><v>2</v></c></row>')).toEqual([
    ...[[], [], ['1'], ['2']],
  ]);
});

test('of merged cells the first has the text', async () => {
  const row = (at: number) =>
    `<row r="${at}">${[...'ABCD'].map((name) => `<c r="${name}${at}"><v>${at}</v></c>`).join('')}</row>`;
  const merged = `<mergeCells><mergeCell ref="B1:C2"/><mergeCell ref="A3:XFD9"/><mergeCell ref="D1"/><mergeCell/>
    <mergeCell ref="A1:none"/><mergeCell ref="A1:E3-"/></mergeCells>`;
  expect(await read(`${row(1)}${row(2)}${row(3)}${row(4)}`, {}, merged)).toEqual([
    ...[['1', '1', '', '1'], ['2', '', '', '2'], ['3']],
  ]);
});

test('sheets are found by the relations and shown in their order, the hidden ones last', async () => {
  const one = (value: number) => sheet(`<row><c s="1"><v>${value}</v></c></row>`);
  const file = zip({
    '_rels/.rels': relations({
      x: [`${STRICT}/extendedProperties`, 'docProps/app.xml'],
      y: [`${STRICT}/officeDocument`, '/Book/Main.xml'],
    }),
    // Without looks and texts, and counted from 1904.
    'book/main.xml': `<workbook><workbookPr date1904="true"/><sheets>
      <sheet name="Rates" state="veryHidden" r:id="a"/><sheet name="Q1 &amp; Q2" sheetId="9" r:id="b"/>
      <sheet name="Chart" r:id="c"/><sheet name="Last" state="visible" rel:id="d"/></sheets></workbook>`,
    'book/_rels/main.xml.rels': relations({
      d: [`${STRICT}/worksheet`, '../other/sheet1.xml'],
      a: [`${STRICT}/worksheet`, 'sheet2.xml'],
      b: [`${STRICT}/worksheet`, '/book/sheet9.xml'],
      c: [`${STRICT}/chartsheet`, 'sheet3.xml'],
      e: [`${STRICT}/styles`, 'styles.xml'],
    }),
    'book/styles.xml': '<a><cellXfs><xf numFmtId="0"/><xf numFmtId="14"/></cellXfs></a>',
    'other\\sheet1.xml': one(1),
    'book/sheet2.xml': one(2),
    'book/sheet9.xml': one(3),
  });
  const book = await bookOf(file);
  expect(book.map(({ name }) => name)).toEqual(['Q1 & Q2', 'Last', 'Rates (hidden)']);
  const cells = await Promise.all(book.map(async (leaf) => rowsOf(await leaf.open())));
  expect(cells).toEqual([[['1904-01-04']], [['1904-01-02']], [['1904-01-03']]]);
});

test('a sheet comes over the line when it is opened, and not before', async () => {
  const noise = Array.from({ length: 60_000 }, (_, at) => (at * 7919) % 99_991).join('</t><t>');
  const rows = (name: string) =>
    sheet(`<row><c t="inlineStr"><is><t>${name}${noise}</t></is></c></row>`);
  const file = zip({
    ...partsOf(''),
    'xl/worksheets/sheet1.xml': rows('one'),
    'xl/media/image1.png': noise,
  });
  const { stage, asked, close } = aStage('/a.xlsx', { '/a.xlsx': file });
  const [leaf] = await xlsxBook(stage, await openZip(stage.source));
  const bytes = () => asked.reduce((sum, { length }) => sum + length, 0);
  const before = bytes();
  expect(before).toBeLessThan(file.length / 2);
  const table = await leaf?.open();
  expect(table?.size).toBe(1);
  expect(bytes() - before).toBeGreaterThan(100_000);
  close();
  expect(await leaf?.open().catch((error: Error) => error.name)).toBe('AbortError');
});

test('the workbooks of the samples', async () => {
  const [plan, spending, rates, ...rest] = await bookOf(budget());
  expect([plan?.name, spending?.name, rates?.name, rest.length]).toEqual([
    ...['Budget 2026', 'Spending', 'Rates (hidden)', 0],
  ]);
  const rows = plan && (await rowsOf(await plan.open()));
  expect(rows?.slice(0, 4)).toEqual([
    ...[['What we may spend'], [], ['Team', 'Planned 2026', 'Spent', 'Share', 'Until']],
    ['Packing', '48,000.00 €', '30,000.00 €', '62.5%', '2026-03-28'],
  ]);
  const paid = await spending?.open();
  expect([paid?.size, (await paid?.rows(1, 2))?.[0]?.map(({ text }) => text)]).toEqual([
    61,
    ['2026-01-05', 'Boxes, no. 1', '12.50 €', 'FALSE'],
  ]);
  // What is made of signs that a page would follow stays text.
  const [first] = await bookOf(markup());
  expect(first?.name).toBe('<b onclick="ran = true">Sums</b>');
  expect((first && (await rowsOf(await first.open())))?.flat().join()).toContain('<script>');
});
