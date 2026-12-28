import { expect, test } from '@ultimat3/testing';
import { toldIn } from '../errors';
import type { Table } from '../grid/book';
import { aStage } from '../testing/file';
import { csvBook } from './csv';

const MB = 1024 * 1024;

const open = async (file: string | Uint8Array, name = 'a.csv'): Promise<Table> => {
  const book = await csvBook(aStage(`/${name}`, { [`/${name}`]: file }).stage);
  expect(book.map((leaf) => leaf.name)).toEqual([name]);
  return (await book[0]?.open()) as Table;
};
const cellsOf = async (table: Table, from = 0, to = table.size): Promise<string[][]> =>
  (await table.rows(from, to)).map((row) => row.map(({ text }) => text));
/** All of it, the names of its columns first. */
const all = async (file: string | Uint8Array, name?: string): Promise<string[][]> => {
  const table = await open(file, name);
  return [[...table.columns], ...(await cellsOf(table))];
};
/** Its rows, without the letters over them: none of these has a head. */
const rows = async (file: string | Uint8Array, name?: string): Promise<string[][]> => {
  const [letters, ...rest] = await all(file, name);
  expect(letters?.[0] ?? 'A').toBe('A');
  return rest;
};
const why = async (file: string | Uint8Array): Promise<string | undefined> =>
  open(file).then(
    () => undefined,
    (error) => toldIn(error).reason,
  );
const bytes = (signs: string) => Uint8Array.from(signs, (sign) => sign.charCodeAt(0));
const utf16 = (text: string, isLittle: boolean) => {
  const file = new Uint8Array(text.length * 2);
  const view = new DataView(file.buffer);
  for (let at = 0; at < text.length; at += 1) view.setUint16(at * 2, text.charCodeAt(at), isLittle);
  return file;
};

test('a file that is no text is refused, before all of it is loaded', async () => {
  const { stage, asked } = aStage('/a.csv', { '/a.csv': new Uint8Array(MB) });
  expect(await csvBook(stage).catch((error) => toldIn(error).reason)).toBe('broken');
  expect(asked).toHaveLength(1);
  expect(await why(bytes('\x89PNG\r\n\x1a\n\0\0\0\rIHDR'))).toBe('broken');
});

test('a quote that is never closed takes nothing with it, and is said', async () => {
  const table = await open('a,b\n1,"x\n2,y\n3,z\n');
  expect(table.columns).toEqual(['a', 'b']);
  expect(await cellsOf(table)).toEqual([
    ['1', '"x'],
    ['2', 'y'],
    ['3', 'z'],
  ]);
  expect(table.note).toContain('line 2 ');
  expect((await open('a,b\n1,"x\n"\n')).note).toBeUndefined();
  expect(await rows('"')).toEqual([['"']]);
});

test('nor does one that would close where the next cell opens', async () => {
  const table = await open('sep=,\r\n1,"x\r\n2,y\r\n3,"z, z"\r\n4,"""w"""');
  expect(await cellsOf(table)).toEqual([
    ['1', '"x'],
    ['2', 'y'],
    ['3', 'z, z'],
    ['4', '"w"'],
  ]);
  // The first line is one of the file, whatever it is for.
  expect(table.note).toContain('line 2 ');
});

test('nor in a file of an old Mac, and a blank behind the last quote changes nothing', async () => {
  expect(await rows('1,"x\r2,y\r3,"z"')).toEqual([
    ['1', '"x'],
    ['2', 'y'],
    ['3', 'z'],
  ]);
  expect(await rows('1,"x\ny" ,z')).toEqual([['1', 'x\ny', 'z']]);
});

test('a cell in quotes that goes on for longer than anybody writes is none', async () => {
  const long = 'line\n'.repeat(MB / 5 + 1);
  const table = await open(`1,"${long}",2\n`);
  expect(table.size).toBe(Math.floor(MB / 5) + 2);
  expect(table.note).toContain('line 1 ');
  const short = 'line\n'.repeat(1000);
  expect(await rows(`1,"${short}",2\n`)).toEqual([['1', short, '2']]);
});

test('a line with more cells than Excel has columns is no table', async () => {
  expect(await why(','.repeat(16_384))).toBe('tooLong');
  expect((await open(','.repeat(16_383))).columns).toHaveLength(16_384);
});

test('of a long file the beginning is shown, to its last whole row, and that there is more', async () => {
  const line = `${'x'.repeat(98)}\n`;
  const file = new Uint8Array(17 * MB).fill(120);
  for (let at = 98; at < file.length; at += line.length) file[at] = 10;
  // A quote that is open where it was cut: its row goes on behind that.
  file[16 * MB - ((16 * MB) % 99) - 99] = 34;
  const { stage, asked } = aStage('/a.csv', { '/a.csv': file });
  const steps: number[] = [];
  const [leaf] = await csvBook({ ...stage, progress: (got, of) => steps.push(got / of) });
  const table = (await leaf?.open()) as Table;
  expect(table.more).toBe(true);
  expect(table.size).toBe(Math.floor((16 * MB) / 99) - 1);
  expect(await cellsOf(table, table.size - 1)).toEqual([[line.trim()]]);
  expect(Math.max(...asked.map(({ at, length }) => at + length))).toBe(16 * MB);
  expect([steps[0], steps.length, steps.at(-1)]).toEqual([1 / 16, 16, 1]);
});

test('the row that was cut has no part in how many columns there are', async () => {
  const file = new Uint8Array(17 * MB).fill(44);
  file.set(Buffer.from('1,2\n3,4\n'));
  expect(await why(file)).toBe('tooLong');
  file.fill(120, 20);
  expect((await open(file)).columns).toEqual(['A', 'B']);
});

test('of one with a first row that is longer than that nothing can be shown', async () => {
  expect(await why(new Uint8Array(16 * MB + 1).fill(120))).toBe('tooLong');
});

test('there are as many rows as Excel has, and then it says that there are more', async () => {
  const line = '1,2\n';
  const table = await open(line.repeat(2 ** 20));
  expect([table.size, table.more]).toEqual([2 ** 20, false]);
  const longer = await open(line.repeat(2 ** 20 + 1));
  expect([longer.size, longer.more]).toEqual([2 ** 20, true]);
  expect(await cellsOf(longer, 2 ** 20 - 1)).toEqual([['1', '2']]);
});

test('a closed window ends the work', async () => {
  const { stage, close } = aStage('/a.csv', { '/a.csv': '1,2\n'.repeat(MB) });
  let turns = 0;
  const book = csvBook({
    ...stage,
    progress: (got, of) => {
      if (got === of) setTimeout(close);
    },
    still: (work) => {
      turns += 1;
      return stage.still(work);
    },
  });
  await expect(book).rejects.toThrow();
  // Its first bytes, four pieces, and the first pause of those that follow.
  expect(turns).toBe(6);
});

test('quotes hold signs, quotes and the ends of lines', async () => {
  expect(await rows('1,"a, b","say ""hi""","one\r\ntwo\nthree\rfour",""\n')).toEqual([
    ['1', 'a, b', 'say "hi"', 'one\r\ntwo\nthree\rfour', ''],
  ]);
  expect(await rows('"""",""""""\n')).toEqual([['"', '""']]);
});

test('a quote in the middle of a cell is a letter, and one with words after it is shown as it stands', async () => {
  expect(await rows('1,3" pipe,5\' 7"\n2,="007",a"b"c')).toEqual([
    ['1', '3" pipe', '5\' 7"'],
    ['2', '="007"', 'a"b"c'],
  ]);
  expect(await rows('1,"Weird Al" Yankovic,x\n2,"Smith, J" Jr,y\n3,"a" or "b",z')).toEqual([
    ['1', '"Weird Al" Yankovic', 'x'],
    ['2', '"Smith, J" Jr', 'y'],
    ['3', '"a" or "b"', 'z'],
  ]);
});

test('a blank beside quotes is none of the cell, and beside words it is', async () => {
  expect(await rows('1, "Smith, John" , x\n')).toEqual([['1', 'Smith, John', ' x']]);
});

test('a line ends as Windows, Unix and old Macs end it, and the last one as it likes', async () => {
  for (const end of ['\r\n', '\n', '\r', '\r\r\n', '\n\n\n']) {
    for (const last of ['', end]) {
      expect(await rows(`1,a${end}2,b${last}`)).toEqual([
        ['1', 'a'],
        ['2', 'b'],
      ]);
    }
  }
});

test('in a file of one column an empty line is a value that is not there', async () => {
  const table = await open('reading\n21\n\n23\n');
  expect([table.columns, await cellsOf(table)]).toEqual([['reading'], [['21'], [''], ['23']]]);
  expect(await rows('\n\n1\n\n\n2\n\n')).toEqual([['1'], [''], [''], ['2'], ['']]);
  // As Python writes it on Windows: that is one end of a line, and not two.
  expect(await rows('1\r\r\n2\r\r\n')).toEqual([['1'], ['2']]);
  // Its second column comes late.
  expect(await rows('1\n\n\n2\n\n3,4\n\n5')).toEqual([['1'], ['2'], ['3', '4'], ['5']]);
});

test('an empty line is no row, and one of empty cells is', async () => {
  expect(await rows('\n\n1,2\n\n,\n""\n')).toEqual([['1', '2'], ['', ''], ['']]);
});

test('a file with nothing in it is a table with nothing in it', async () => {
  for (const file of ['', '\n\r\n', '\ufeff', 'sep=;']) {
    expect(await open(file)).toMatchObject({ columns: [], size: 0, more: false });
  }
});

test('rows are as long as they are, and there is a column for each cell of the longest', async () => {
  const table = await open('1,2\n3\n4,5,6,\n');
  expect(table.columns).toEqual(['A', 'B', 'C', 'D']);
  expect(await cellsOf(table)).toEqual([['1', '2'], ['3'], ['4', '5', '6', '']]);
  const wide = (await open(','.repeat(702))).columns;
  expect([wide[25], wide[26], wide[701], wide[702]]).toEqual(['Z', 'AA', 'ZZ', 'AAA']);
});

test('its letters are UTF-8, UTF-16 with a mark, or those of Windows', async () => {
  const text = 'größe;1,5 €\n"ж;\n字";2,5 €\n';
  const read = [
    ['größe', '1,5 €'],
    ['ж;\n字', '2,5 €'],
  ];
  expect(await rows(text)).toEqual(read);
  expect(await rows(`\ufeff${text}`)).toEqual(read);
  expect(await rows(utf16(`\ufeff${text}`, true))).toEqual(read);
  expect(await rows(utf16(`\ufeff${text}`, false))).toEqual(read);
  expect(await rows(bytes('gr\xf6\xdfe;1,5 \x80\n'))).toEqual([['größe', '1,5 €']]);
});

test('a row in other letters does not spoil those around it', async () => {
  const utf8 = Buffer.from('1,größe\n');
  expect(await rows(Buffer.concat([utf8, bytes('2,gr\xf6\xdfe\n'), utf8]))).toEqual([
    ['1', 'größe'],
    ['2', 'größe'],
    ['1', 'größe'],
  ]);
});

test('one broken byte does not make another language of its row', async () => {
  const cut = Buffer.from('1,Zürich\n2,Jürgen Groß,Kö');
  expect(await rows(Buffer.concat([cut.subarray(0, -1), bytes('\n3,K\xf6ln\n')]))).toEqual([
    ['1', 'Zürich'],
    ['2', 'Jürgen Groß', 'K\ufffd'],
    ['3', 'Köln'],
  ]);
});

test('a cell that is still open where the sample ends has no say in the sign', async () => {
  const code = (count: number): string =>
    Array.from({ length: count }, (_, at) => `const v = f(${at});`).join('\n');
  const file = (count: number): string =>
    `id,name,code\n${[1, 2, 3].map((at) => `${at},a;b,"${code(count)}"\n`).join('')}`;
  // The second is open at 32 KB; then the first is, and there is not one whole row beside the head.
  for (const count of [1000, 4000, 30_000]) {
    const table = await open(file(count));
    expect([table.columns, table.size, table.note]).toEqual([['id', 'name', 'code'], 3, undefined]);
    expect(await cellsOf(table, 2)).toEqual([['3', 'a;b', code(count)]]);
  }
});

test('where a few rows fill the sample, more of the file is looked at', async () => {
  const long = 'a, b\n'.repeat(20_000);
  expect(await rows(`Sales\n1;"${long}"\n2;"${long}"\n`)).toEqual([
    ['Sales'],
    ['1', long],
    ['2', long],
  ]);
  // Behind such a cell there may be very many rows.
  expect((await open(`1;"${long.repeat(8)}"\n${';\n'.repeat(600_000)}`)).size).toBe(600_001);
  // Of a row that is longer than all that, its beginning is.
  const longer = 'a, b\n'.repeat(180_000);
  expect(await rows(`1;"${longer}";"${longer}";"${longer}"`)).toEqual([
    ['1', longer, longer, longer],
  ]);
});

test('a sign that stands in a row more often than there are columns is in its texts', async () => {
  const list = 'a,'.repeat(20_000);
  expect(await rows(`x;${list}\ny;${list}\n`)).toEqual([
    ['x', list],
    ['y', list],
  ]);
});

test('a quote that is never closed has no say in it either', async () => {
  const table = await open(`x;y\n1;"a\n${'2,5;b, c, d\n'.repeat(200_000)}`);
  expect([table.columns, table.size]).toEqual([['x', 'y'], 200_001]);
  expect(table.note).toContain('line 2 ');
});

test('where two signs are as even, the comma stands between cells unless they tell otherwise', async () => {
  expect(await rows('1,Mozilla (X11; Linux),200\n2,Mozilla (Windows; x64),404\n')).toEqual([
    ['1', 'Mozilla (X11; Linux)', '200'],
    ['2', 'Mozilla (Windows; x64)', '404'],
  ]);
  expect(await rows('a;b,c\nd;e,f\n')).toEqual([
    ['a;b', 'c'],
    ['d;e', 'f'],
  ]);
  // The commas are in the numbers, or in the middle of sentences.
  for (const row of ['Mug;1,5 €', 'Miller, Ann;Bern, West', '1,5;2,5']) {
    expect(await rows(`${row}\n${row}\n`)).toEqual([row.split(';'), row.split(';')]);
  }
  // One row of twenty is longer, which is no reason to part the numbers of all.
  const lines = [...Array.from({ length: 20 }, () => 'Mug;1,5'), 'Mug;x;1,5'];
  expect(await rows(lines.join('\n'))).toEqual(lines.map((line) => line.split(';')));
});

test('the sign between cells is the one that makes the rows even', async () => {
  // More commas than semicolons, in every row but the first.
  expect(await all('x;y\n1,5;a, b, c\n2,5;d, e, f\n')).toEqual([
    ['x', 'y'],
    ['1,5', 'a, b, c'],
    ['2,5', 'd, e, f'],
  ]);
  expect(await rows('1,5;2,5\n3,5;4,5\n')).toEqual([
    ['1,5', '2,5'],
    ['3,5', '4,5'],
  ]);
  expect(await rows('1|a,b\n2|c\n')).toEqual([
    ['1', 'a,b'],
    ['2', 'c'],
  ]);
  expect(await rows('1\ta;b,c\n2\td;e,f\n')).toEqual([
    ['1', 'a;b,c'],
    ['2', 'd;e,f'],
  ]);
});

test('a tab between words speaks for tabs, and one at the end of a cell does not', async () => {
  const row = ['2024-09-10', 'https://a.example/0?x=1;y=2', 'Smith, John'];
  expect(await rows(`${row.join('\t')}\n`.repeat(20))).toEqual(Array(20).fill(row));
  expect(await rows('A12\t,B34\t\nA13\t,B35\t\n')).toEqual([
    ['A12\t', 'B34\t'],
    ['A13\t', 'B35\t'],
  ]);
});

test('a sign in quotes is not counted, and in a few rows it is a letter', async () => {
  expect(await rows('1,"a;b"\n2,"c;d"\n')).toEqual([
    ['1', 'a;b'],
    ['2', 'c;d'],
  ]);
  expect(await rows('Anna\nBerta; Carl\nDora\n')).toEqual([['Anna'], ['Berta; Carl'], ['Dora']]);
  expect(await rows('Anna\nBerta, Carl\nDora\n')).toEqual([['Anna'], ['Berta', ' Carl'], ['Dora']]);
});

test('where rows are of different lengths, the first one tells more than the others', async () => {
  const lines = ['a;b;c', '1,5;2;3', '1,5;2', '1,5;2;3', '1,5;2', '1,5'];
  expect(await all(lines.join('\n'))).toEqual(lines.map((line) => line.split(';')));
});

test('a file called .tsv has tabs between its cells, unless it has none', async () => {
  expect(await rows('a,b\tc,d\ne,f\tg,h\ti\n', 'a.tsv')).toEqual([
    ['a,b', 'c,d'],
    ['e,f', 'g,h', 'i'],
  ]);
  expect(await rows('Anna, B\n1', 'a.TSV')).toEqual([['Anna, B'], ['1']]);
  expect(await rows('1;2\n3;4', 'a.tsv')).toEqual([
    ['1', '2'],
    ['3', '4'],
  ]);
});

test('the first line of Excel says the sign, and is no row', async () => {
  for (const line of ['sep=;\r\n', '"SEP=;"\n', 'sep=;\r']) {
    expect(await rows(`${line}1,2;3\n4,5\n6,7`)).toEqual([['1,2', '3'], ['4,5'], ['6,7']]);
  }
  expect(await rows('sep=\t\n1,2\n')).toEqual([['1,2']]);
  expect(await rows('sep=^\n1^2\n')).toEqual([['1', '2']]);
  // Settings, and not a word to Excel.
  expect(await rows('sep=a\n1\n')).toEqual([['sep=a'], ['1']]);
});

test('names over values are a head, and stay as they are', async () => {
  expect(await all('name,,name\nAnna,1,2\nBerta,3,4\n')).toEqual([
    ['name', '', 'name'],
    ['Anna', '1', '2'],
    ['Berta', '3', '4'],
  ]);
  for (const value of [
    '2026-12-28',
    '2026-12-28T10:00:00Z',
    'a@b.c',
    'https://a.b',
    'true',
    '-5 %',
  ])
    expect((await open(`Who,What\nAnna,${value}\nBerta,${value}\n`)).columns).toEqual([
      'Who',
      'What',
    ]);
  // A row that is longer than it has a column without a name.
  expect((await open('Who,Size\nAnna,1\nBerta,2\nCarl,3,x\n')).columns).toEqual([
    'Who',
    'Size',
    '',
  ]);
  expect(await all('first_name,city\nAnna,Berlin\nBerta,New York\n')).toEqual([
    ['first_name', 'city'],
    ['Anna', 'Berlin'],
    ['Berta', 'New York'],
  ]);
});

test('names over codes are a head when there are enough of them', async () => {
  const codes = (count: number): string =>
    Array.from({ length: count }, (_, at) => `Mug,A${at}F\n`).join('');
  expect((await open(`Item,Code\n${codes(5)}`)).columns).toEqual(['Item', 'Code']);
  expect((await open(`Item,Code\n${codes(4)}`)).columns).toEqual(['A', 'B']);
  expect((await open(`Item,B2C\n${codes(5)}`)).columns).toEqual(['A', 'B']);
  expect((await open(`Item,Code\n${codes(5)}Mug,none\n`)).columns).toEqual(['A', 'B']);
});

test('a row is no head as long as it can be one of the others', async () => {
  for (const file of [
    'name,size\n',
    'Name,Anna\nAge,31\n',
    'Anna,Berlin\nBerta,Paris\n',
    'info,ready\nwarn,Disk full\ninfo,Too hot\n',
    'Anna,1\nBerta,2\nCarl,3\n',
    'Anna,n/a\nBerta,2\nCarl,3\n',
    'Land,2019\nPeru,5\nKuba,6\n',
    'Sales\n1,2\n3,4\n',
    ',x\n1,y\n2,z\n',
  ]) {
    expect([file, (await open(file)).columns]).toEqual([file, ['A', 'B']]);
  }
});

test('with a head the first row that is asked for is the one below it', async () => {
  const table = await open('id\n1\n2\n3\n');
  expect([table.columns, table.size]).toEqual([['id'], 3]);
  expect(await cellsOf(table, 1, 3)).toEqual([['2'], ['3']]);
});

test('numbers are numbers in the ways of many countries', async () => {
  const numbers = [
    ...['0', '7', '-3e5', '1.5E-10', '+5', '−4', '.5', '0,5', '1234567', '3.14159', ' 42 '],
    ...['1,234.56', '1.234,56', '1,234', '1.234.567.890', '1 234 567,8', '1\u202f234', "1'234.50"],
    ...['12 %', '12%', '+3 %', '-1.234,5 %'],
  ];
  const others = [
    ...['007', '0049170123', '+49 170 1234567', '+49 170 123 456', '+491701234567', '030 123 456'],
    ...['192.168.100.200', '1.2.3', '1,2,3', '1,234,56', '2026-12-28', '12:30', '555-1234'],
    ...['', ' ', '-', '%', '.', '1.', '5 kg', '12e4567', '1.234.56', 'e5', `1${'0'.repeat(40)}`],
  ];
  const kinds = async (texts: readonly string[]): Promise<string[]> => {
    const table = await open(`sep=;\n${texts.map((text) => `x;${text}\n`).join('')}`);
    const cells = (await table.rows(0, table.size)).map((row) => row[1]);
    return cells.flatMap((cell) => (cell?.is === 'number' ? [cell.text] : []));
  };
  expect(await kinds(numbers)).toEqual(numbers);
  expect(await kinds(others)).toEqual([]);
});

test('what was read once is not read again', async () => {
  const { stage, asked } = aStage('/a.csv', { '/a.csv': 'a;1\n'.repeat(50_000) });
  const [leaf] = await csvBook(stage);
  const before = asked.length;
  const table = (await leaf?.open()) as Table;
  expect(await cellsOf(table, 49_999)).toEqual([['a', '1']]);
  expect(await leaf?.open()).toBe(table);
  expect(asked).toHaveLength(before);
});

/** Numbers that are the same each time: https://en.wikipedia.org/wiki/Linear_congruential_generator */
const dice = (seed: number) => {
  let now = seed;
  const under = (most: number): number => {
    now = (Math.imul(now, 1_664_525) + 1_013_904_223) >>> 0;
    return Math.floor((now / 2 ** 32) * most);
  };
  return { under, one: <T>(of: readonly T[]): T => of[under(of.length)] as T };
};
const WORDS = ['alpha', 'x y', '', '0.25', '2026-01-02', 'é', 'fox; dog', 'a, b', '"so"', 'a | b'];
const LINES = ['  const x = f(1);', '', '}', 'if (a == 3) {', '  call(a, b);', '  z["k"] = 4;'];

test('what was written is read again, whatever stands in its cells', async () => {
  for (let seed = 1; seed <= 150; seed += 1) {
    const { under, one } = dice(seed);
    const [sign, end] = [one([',', ',', ';', '\t', '|']), one(['\n', '\r\n'])];
    const [width, most, isAll] = [1 + under(6), one([1, 5, 50, 1500]), under(2) === 0];
    const cell = (at: number): string => {
      if (at === 0) return String(under(1000));
      if (at < width - 1) return one(WORDS);
      return Array.from({ length: 1 + under(most) }, () => one(LINES)).join('\n');
    };
    const names = Array.from({ length: width }, (_, at) => (at === 0 ? 'id' : `col${at}`));
    const written = Array.from({ length: 3 + under(20) }, () => names.map((_, at) => cell(at)));
    const quoted = (text: string): string =>
      isAll || /[",;|\t\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
    const hasHead = under(3) > 0;
    const file = (hasHead ? [names, ...written] : written)
      .map((row) => row.map(quoted).join(sign) + end)
      .join('');
    const table = await open(file);
    const letters = [...'ABCDEF'].slice(0, width);
    expect([seed, table.note, table.columns]).toEqual([seed, undefined, hasHead ? names : letters]);
    expect([seed, await cellsOf(table)]).toEqual([seed, written]);
  }
});
