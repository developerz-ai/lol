import { expect, test } from '@ultimat3/testing';
import { opened, stock } from '../../../../../../../packages/relay/dev/samples/open';
import { zip } from '../../../../../../../packages/relay/dev/samples/packed';
import { toldIn } from '../errors';
import type { Book, Table } from '../grid/book';
import { aStage, t } from '../testing/file';
import { openZip } from '../zip';
import { MOST_CELLS } from './cells';
import { odsBook } from './ods';

const bookOf = async (file: Uint8Array): Promise<Book> => {
  const { stage } = aStage('/a.ods', { '/a.ods': file });
  return odsBook(stage, await openZip(stage.source));
};
const named = (rows: string, name = 'One'): string =>
  `<table:table table:name="${name}">${rows}</table:table>`;
const open = async (rows: string): Promise<Table> => {
  const [leaf] = await bookOf(opened(named(rows)));
  return leaf === undefined ? expect.unreachable('it has a sheet') : leaf.open();
};
const rowsOf = async (table: Table): Promise<string[][]> =>
  (await table.rows(0, table.size)).map((row) => row.map(({ text }) => text));
const read = async (rows: string): Promise<string[][]> => rowsOf(await open(rows));
const why = (work: Promise<unknown>) =>
  work.then(
    () => 'it was read',
    (error: Error & { code?: string }) =>
      error.code === 'X_LOL_NOT_SHOWN' ? toldIn(error).reason : String(error),
  );
const row = (cells: string, more = ''): string =>
  `<table:table-row${more}>${cells}</table:table-row>`;
const cell = (says: string, inside = ''): string =>
  `<table:table-cell ${says}>${inside}</table:table-cell>`;
const words = (inside: string): string => cell('', `<text:p>${inside}</text:p>`);
const times = (what: 'rows' | 'columns', many: number | string): string =>
  ` table:number-${what}-repeated="${many}"`;

test('the sheets of the sample, as the program that wrote it has shown them', async () => {
  const book = await bookOf(stock());
  expect(book.map(({ name }) => name)).toEqual(['Stock', 'Shelves', 'Rates (hidden)']);
  const [first, second, third] = await Promise.all(book.map(({ open: read }) => read()));
  expect(first).toMatchObject({ size: 5, more: false, columns: [...'ABCDE'] });
  const [head, , , , last] = (await first?.rows(0, 5)) ?? [];
  expect(head?.[4]).toEqual({ text: 'Counted on' });
  expect(last).toEqual([
    { text: 'Labels  & stamps' },
    { text: '375', is: 'number' },
    { text: '0,09 €', is: 'number' },
    { text: '18,75 %', is: 'number' },
    { text: '04.03.2026', is: 'number' },
  ]);
  expect(second && (await rowsOf(second))).toEqual(Array(24).fill(['a shelf', '15,00 €']));
  expect(third && (await rowsOf(third))).toEqual([['USD', '1,08']]);
});

test('a cell without words says its value, each kind as it is meant', async () => {
  const table = await open(
    row(
      [
        ...['"float" office:value="0.30000000000000004"', '"percentage" office:value="0.07"'],
        '"currency" office:value="-12.5" office:currency="EUR"',
        ...[
          '"date" office:date-value="2024-01-05"',
          '"date" office:date-value="2024-01-05T10:20:00"',
        ],
        ...['"time" office:time-value="PT34H05M09.5S"', '"time" office:time-value="soon"'],
        ...['"boolean" office:boolean-value="true"', '"string" office:string-value="a &lt; b"'],
        ...['"float" office:value="many"', '"void"', '"constructor"'],
      ]
        .map((says) => cell(`office:value-type=${says}`))
        .join(''),
    ),
  );
  const number = (text: string) => ({ text, is: 'number' });
  expect((await table.rows(0, 1))[0] as unknown).toEqual([
    ...['0.3', '7%', '-12.5 EUR', '2024-01-05', '2024-01-05 10:20:00', '34:05:09.5'].map(number),
    ...[number('soon'), { text: 'TRUE' }, { text: 'a < b' }, number('many')],
  ]);
});

test('the words of a cell are those of its own paragraphs, with blanks and lines as they are meant', async () => {
  const spaced = words(
    `two\n   blanks<text:s/><text:s text:c="3"/>|<text:tab/>|<text:line-break/>next <text:span>in <text:a>a <text:span>link</text:span>, </text:a>there</text:span> and on`,
  );
  const remark = `<office:annotation><dc:creator>Ann</dc:creator><text:p>a remark</text:p></office:annotation>`;
  const drawn = `<draw:frame><draw:text-box><text:p>drawn</text:p></draw:text-box></draw:frame>`;
  const within = `<table:table table:name="within">${row(words('in it'))}</table:table>`;
  expect(
    await read(
      row(
        spaced +
          cell(
            '',
            `${remark}<text:p>first</text:p>${drawn}<text:p/><text:p>third</text:p>${within}`,
          ) +
          words(
            `<text:ruby><text:ruby-base>字</text:ruby-base><text:ruby-text>aloud</text:ruby-text></text:ruby> read`,
          ) +
          words('_x0041_ \u202e&#27;[2J'),
      ),
    ),
  ).toEqual([
    [
      'two blanks    |\t|\nnext in a link, there and on',
      'first\n\nthird',
      '字 read',
      '_x0041_ [2J',
    ],
  ]);
});

test('what is repeated is there as often, and what is empty is not', async () => {
  const table = await open(
    `<table:table-column${times('columns', 16_384)}/>
    <table:table-header-rows>${row(words('a') + cell(times('columns', 2)) + words('b'))}</table:table-header-rows>
    ${row(cell(times('columns', 16_384)), times('rows', 2))}
    <table:table-row-group>${row(cell(times('columns', 3), '<text:p>c</text:p>'), times('rows', 1_000_000))}</table:table-row-group>
    ${row(cell(times('columns', 16_384)), times('rows', 48_573))}`,
  );
  expect([table.size, table.more, table.note]).toEqual([1_000_003, false, undefined]);
  expect(table.columns).toEqual([...'ABCD']);
  expect(await rowsOf({ ...table, size: 4 })).toEqual([
    ['a', '', '', 'b'],
    [],
    [],
    ['c', 'c', 'c'],
  ]);
  expect((await table.rows(1_000_002, 1_000_003))[0]).toHaveLength(3);
  // A cell that another one covers is empty here, and those after it stay where they are.
  expect(
    await read(
      row(
        `${words('a')}<table:covered-table-cell><text:p>b</text:p></table:covered-table-cell>${words('c')}`,
      ),
    ),
  ).toEqual([['a', '', 'c']]);
});

test('a number of times that nobody means takes neither the page nor its memory', async () => {
  for (const many of ['999999999999', '1e99', 'Infinity']) {
    const all = await open(
      row(words('x').replace(' ', times('columns', many)), times('rows', many)),
    );
    // A million rows with as many cells as there are columns, and each is there once.
    expect([many, all.columns.length, all.size, all.more]).toEqual([
      many,
      16_384,
      1_048_576,
      false,
    ]);
    expect((await all.rows(1_048_575, 1_048_576))[0]?.at(-1)?.text).toBe('x');
  }
  for (const many of ['0', '-5', '1.5', 'x', '']) {
    expect([
      many,
      await read(row(words('x').replace(' ', times('columns', many)), times('rows', many))),
    ]).toEqual([many, [['x']]]);
  }
  // Rows below the last one, and cells behind the last column.
  const far = await open(
    row(words('x'), times('rows', 1_048_576)) + row(words('y')) + row(words('z')),
  );
  expect([far.size, far.note]).toEqual([1_048_576, t('look.grid.unread', { many: '2' })]);
  const wide = await open(row(cell(times('columns', 16_384)) + words('x')));
  expect([wide.size, wide.note]).toEqual([0, t('look.grid.unread', { many: '1' })]);
  // More of them than are kept: whole rows, and that there are more.
  const full = words('x').replace(' ', times('columns', 16_384));
  const most = await open(`${row(full)}${row(words('y'))}`.repeat(200));
  expect([most.size, most.more]).toEqual([2 * Math.floor(MOST_CELLS / 16_385), true]);
  // Blanks, by the thousand million.
  const [[blank = ''] = []] = await read(row(words('<text:s text:c="999999999"/>'.repeat(50_000))));
  expect(blank.length).toBeLessThan(33_000);
});

test('blanks that are only counted in the file do not fill the memory, cell after cell', async () => {
  const padded = words('x<text:s text:c="32000"/>');
  const some = await open(row(padded.repeat(100)).repeat(5));
  expect([some.size, (await some.rows(4, 5))[0]?.[99]?.text.length]).toEqual([5, 32_001]);
  // A megabyte of these would be some gigabytes of text.
  expect(await why(open(row(padded.repeat(100)).repeat(120)))).toBe('tooLong');
  // What stands there itself may be as long as the file is.
  const written = words('x'.repeat(30_000));
  expect((await open(row(written.repeat(100)).repeat(15))).size).toBe(15);
});

test('formulas that nobody has worked out are said', async () => {
  const table = await open(
    row(
      cell('table:formula="of:=1+1"') +
        cell('table:formula="of:=1+1" office:value-type="float" office:value="2"') +
        cell('table:formula="of:=&quot;&quot;" office:value-type="string"', '<text:p/>'),
    ),
  );
  expect([await rowsOf(table), table.note]).toEqual([
    [['', '2']],
    t('look.grid.unsolved', { many: '1' }),
  ]);
});

test('what is no such file is refused, and one with a password is said to be one', async () => {
  const good = opened(named(row(words('x'))));
  expect(await why(bookOf(good))).toBe('it was read');
  const content = (part: string) => why(bookOf(opened('', { 'content.xml': part })));
  for (const part of [
    ...['', '<a/>', '<a><table:table table:name="outside"/></a>', '<office:spreadsheet/>'],
    ...['<office:spreadsheet><table:table>', '<!DOCTYPE a><office:spreadsheet/>'],
    '<office:text><table:table table:name="in a letter"/></office:text>',
  ]) {
    expect([part, await content(part)]).toEqual([part, 'broken']);
  }
  const sheets = '<table:table/>'.repeat(1001);
  expect(await why(bookOf(opened(sheets)))).toBe('tooLong');
  const locked =
    '<manifest:manifest><manifest:file-entry manifest:full-path="content.xml"><manifest:encryption-data/></manifest:file-entry></manifest:manifest>';
  const manifest = { 'META-INF/manifest.xml': locked };
  expect(await why(bookOf(opened('', { ...manifest, 'content.xml': '\x01\x02' })))).toBe('locked');
  // As LibreOffice locks one since 2024: all of it in one part.
  expect(await why(bookOf(zip({ ...manifest, 'encrypted-package': '\x01' })))).toBe('locked');
  // Nothing has to say what is in it.
  const bare = `<office:spreadsheet>${named(row(words('x')), 'a &amp; b')}</office:spreadsheet>`;
  expect((await bookOf(zip({ 'content.xml': bare }))).map(({ name }) => name)).toEqual(['a & b']);
});

test('the sheets come over the line once', async () => {
  const { stage, asked } = aStage('/a.ods', { '/a.ods': stock() });
  const book = await odsBook(stage, await openZip(stage.source));
  const before = asked.length;
  for (const leaf of [...book, ...book]) expect((await leaf.open()).size).toBeGreaterThan(0);
  expect(asked).toHaveLength(before);
});
