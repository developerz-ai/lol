// Quotes that are escaped with a backslash, as MySQL and Spark write them: a file is read so only when
// the standard leaves a quote in it unexplained and this explains every one.
import { expect, test } from '@ultimat3/testing';
import type { Table } from '../grid/book';
import { aStage } from '../testing/file';
import { csvBook } from './csv';

const MB = 1024 * 1024;

const open = async (file: string): Promise<Table> =>
  (await (await csvBook(aStage('/a.csv', { '/a.csv': file }).stage))[0]?.open()) as Table;
const cellsOf = async (table: Table): Promise<string[][]> =>
  (await table.rows(0, table.size)).map((row) => row.map(({ text }) => text));
/** All of it; the names of its columns first, where it has a head. */
const read = async (file: string): Promise<string[][]> => {
  const table = await open(file);
  expect(table.note).toBeUndefined();
  const rows = await cellsOf(table);
  return table.columns[0] === 'A' ? rows : [[...table.columns], ...rows];
};

test('a comma behind an escaped quote does not end the cell', async () => {
  expect(await read(String.raw`1,"a \"x, y\" b",2`)).toEqual([['1', 'a "x, y" b', '2']]);
  expect(await read('id,said\n1,"\\"so, what\\""\n2,"7\\", 8\\""\n')).toEqual([
    ['id', 'said'],
    ['1', '"so, what"'],
    ['2', '7", 8"'],
  ]);
  // By the standard there are two whole cells in it, and a quote in the middle of the second.
  expect(await read(String.raw`1,"a\",\"b"`)).toEqual([['1', 'a","b']]);
});

test('nor does the end of a line, which MySQL writes behind a backslash as well', async () => {
  expect(await read('1,"say \\"hi\\"\nand, \\\ngo",x\n2,"\\"",y\n')).toEqual([
    ['1', 'say "hi"\nand, \ngo', 'x'],
    ['2', '"', 'y'],
  ]);
});

test('a backslash that is written twice is one, unless only quotes have one before them', async () => {
  expect(await read(String.raw`1,"C:\\new \"a\"","C:\\"`)).toEqual([['1', 'C:\\new "a"', 'C:\\']]);
  // Spark leaves those that stand before no quote as they are.
  expect(await read(String.raw`1,"\\srv\new \"a\" b\\\"","C:\\"`)).toEqual([
    ['1', '\\\\srv\\new "a" b\\"', 'C:\\'],
  ]);
});

test('which program wrote it is asked of the whole file and not of each cell', async () => {
  // The last row shows that it was Spark: then the backslashes of the first are two as well.
  const others = '3,x\n'.repeat(500);
  const spark = await read(`1,"\\\\srv \\"x\\""\n${others}2,"a\\b"\n`);
  expect([spark[0], spark.at(-1)]).toEqual([
    ['1', '\\\\srv "x"'],
    ['2', 'a\\b'],
  ]);
  // A zero is what MySQL writes for a sign that no text has.
  expect(await read('1,"\\0\\\\srv \\"x\\""\n')).toEqual([['1', '\\0\\srv "x"']]);
  expect(await read('1,"\\\\srv \\"x\\""\n2,"a\\\\b"\n')).toEqual([
    ['1', '\\srv "x"'],
    ['2', 'a\\b'],
  ]);
});

test('the sign between the cells is found in it too', async () => {
  const row = String.raw`"\"a, b\"; c, d, e";"1,5";x`;
  expect(await read(`${row}\n${row}\n`)).toEqual(Array(2).fill(['"a, b"; c, d, e', '1,5', 'x']));
  expect(await read(`sep=;\n${row}\n`)).toEqual([['"a, b"; c, d, e', '1,5', 'x']]);
});

test('a file that the standard explains is read by it, whatever its backslashes would say', async () => {
  // Each is another table when a backslash escapes the quote behind it.
  expect(await read('1,"C:\\",x,"D:\\"\n')).toEqual([['1', 'C:\\', 'x', 'D:\\']]);
  expect(await read('1,"C:\\","",""\n2,"D:\\","",""\n')).toEqual([
    ['1', 'C:\\', '', ''],
    ['2', 'D:\\', '', ''],
  ]);
  expect(await read('1,"he said \\"", and went",2\n')).toEqual([
    ['1', 'he said \\", and went', '2'],
  ]);
  expect(await read('1,"\\""",2\n')).toEqual([['1', '\\"', '2']]);
  expect(await read(String.raw`1,\"a,b\\`)).toEqual([['1', '\\"a', 'b\\\\']]);
});

test('nor is one with a quote that neither way explains', async () => {
  // A quote of its own beside a folder that ends in a backslash.
  expect(await cellsOf(await open('1,3" pipe,"C:\\"\n2,4" pipe,"D:\\"\n'))).toEqual([
    ['1', '3" pipe', 'C:\\'],
    ['2', '4" pipe', 'D:\\'],
  ]);
  expect(await cellsOf(await open('1,"a "b" c","C:\\",x\n'))).toEqual([
    ['1', '"a "b" c"', 'C:\\', 'x'],
  ]);
  // With backslashes there would be no loose quote, and rows that are shorter than the first.
  expect(await read('path,size\n"C:\\a, b\\",5"\n"D:\\a, b\\",7"\n')).toEqual([
    ['path', 'size'],
    ['C:\\a, b\\', '5"'],
    ['D:\\a, b\\', '7"'],
  ]);
  // Both ways to write one, so nobody knows which is meant.
  expect(await cellsOf(await open(String.raw`1,"a \"b\" c","d ""e"" f"`))).toEqual([
    ['1', String.raw`"a \"b\" c"`, 'd "e" f'],
  ]);
  expect(await cellsOf(await open('a,b\n1,"x \\"y\n2,z\n'))).toEqual([
    ['1', '"x \\"y'],
    ['2', 'z'],
  ]);
});

test('a backslash that only ends a cell is none before its quote, however well it would fit', async () => {
  // With backslashes each of these has no quote left over, and rows that are as long as each other.
  const inches =
    'id,spec,price,stock\n1,"Adapter, model A\\",9,1\n2,cable,4,7\n3,monitor 27",199,3\n';
  expect(await read(`${inches}4,mouse,8,2\n`)).toEqual([
    ['id', 'spec', 'price', 'stock'],
    ['1', 'Adapter, model A\\', '9', '1'],
    ['2', 'cable', '4', '7'],
    ['3', 'monitor 27"', '199', '3'],
    ['4', 'mouse', '8', '2'],
  ]);
  expect(await read('path;size\n"C:\\a\\";5"\n"D:\\b\\";7"\n')).toEqual([
    ['path', 'size'],
    ['C:\\a\\', '5"'],
    ['D:\\b\\', '7"'],
  ]);
  // A blank before the sign, another sign than the one of the file, and the end of the line.
  expect(await read('1,"C:\\" ,x\n2,cable,y\n3,27",z\n')).toEqual([
    ['1', 'C:\\', 'x'],
    ['2', 'cable', 'y'],
    ['3', '27"', 'z'],
  ]);
  expect(await read('1,"C:\\"\n2,27"\n')).toEqual([
    ['1', 'C:\\'],
    ['2', '27"'],
  ]);
  // Also where the two ways would not have the same sign between the cells.
  expect(await read('path;size, in\n"C:\\a\\";5", old\n"D:\\b\\";7", new\n')).toEqual([
    ['path', 'size, in'],
    ['C:\\a\\', '5", old'],
    ['D:\\b\\', '7", new'],
  ]);
  // Nor is one that is written twice, for that is how the standard has it too.
  expect(await read('1,"\\"",",27"\n')).toEqual([['1', '\\",', '27"']]);
  // Nor does one count that stands in a row below: it is in a cell of its own there.
  expect(await read('id,path,x\n1,"C:\\",a\n2,say \\"hi\\" 27",b\n')).toEqual([
    ['id', 'path', 'x'],
    ['1', 'C:\\', 'a'],
    ['2', 'say \\"hi\\" 27"', 'b'],
  ]);
  // Nor one that stands in the row itself, where its cell would go on into the next.
  expect(await read('id,path,x,y\n1,"C:\\",say \\"hi\\",4\n2,3,27",b\n')).toEqual([
    ['id', 'path', 'x', 'y'],
    ['1', 'C:\\', 'say \\"hi\\"', '4'],
    ['2', '3', '27"', 'b'],
  ]);
  // Here the standard finds quotes that nothing closes, and none with a backslash on their line.
  expect(await cellsOf(await open('1,2,",\\\n3,x y,say \\"hi\\",4\n5,6,",9\n'))).toEqual([
    ['1', '2', '"', '\\'],
    ['3', 'x y', 'say \\"hi\\"', '4'],
    ['5', '6', '"', '9'],
  ]);
});

test('that all rows have one cell is no sign of a table where the standard finds more', async () => {
  const file = 'path;size\n"C:\\a\\";5"\n"D:\\b\\";7"\n"E:\\c \\"d\\" \\";9"\n';
  expect((await cellsOf(await open(file))).map((row) => row.length)).toEqual([2, 2, 2]);
  expect(await read('"say \\"hi\\" there"\n"a \\"b\\" c"\n')).toEqual([
    ['say "hi" there'],
    ['a "b" c'],
  ]);
});

test('where only the way with backslashes finds too much in a row, the standard has read it', async () => {
  const commas = ','.repeat(20_000);
  const row = `1,"x\\"y,"${commas}",z\n`;
  const cells = ['1', '"x\\"y', commas, 'z'];
  expect(await cellsOf(await open(row))).toEqual([cells]);
  expect(await cellsOf(await open(`0,a,b,c\n${row}`))).toEqual([['0', 'a', 'b', 'c'], cells]);
});

test('a row that is too long by the standard alone is read with its backslashes', async () => {
  const commas = ','.repeat(20_000);
  for (const said of ['', 'sep=,\n']) {
    const file = `${said}1,"x \\"y\\"${commas}",z\n`;
    expect(await cellsOf(await open(file))).toEqual([['1', `x "y"${commas}`, 'z']]);
  }
  // Without a sign that the backslash is there for the quote it stays too long.
  const file = `1,"C:\\",27",${commas}\n`;
  await expect(open(file)).rejects.toThrow('tooLong');
});

test('a folder beside inches and a text with a quote in it are the same signs: the standard has it', async () => {
  // `x",y` or a folder and 27 inches: nothing in the file says which, so it is what it always was.
  for (const [file, cells] of [
    ['1,"x\\",y",2', ['1', 'x\\', 'y"', '2']],
    ['1,"C:\\",27",2', ['1', 'C:\\', '27"', '2']],
  ] as const) {
    expect(await read(`sep=,\n${file}\n`)).toEqual([[...cells]]);
  }
});

test('of a long one the row that was cut has no part in it', async () => {
  const row = `1,"${'x'.repeat(90)} \\"a, b\\""\n`;
  const table = await open(row.repeat(Math.ceil((17 * MB) / row.length)));
  expect([table.more, table.columns.length, table.note]).toEqual([true, 2, undefined]);
  expect((await table.rows(table.size - 1, table.size))[0]?.[1]?.text).toEndWith(' "a, b"');
});

/** Numbers that are the same each time: https://en.wikipedia.org/wiki/Linear_congruential_generator */
const dice = (seed: number) => {
  let now = seed;
  return <T>(of: readonly T[]): T => {
    now = (Math.imul(now, 1_664_525) + 1_013_904_223) >>> 0;
    return of[Math.floor((now / 2 ** 32) * of.length)] as T;
  };
};
const WORDS = ['alpha', 'x y', '', '0.25', 'é', 'a, b', '"so"', '"a, b"', '"', '5" x 7"', 'C:\\'];

test('what was written is read again, in either way to write it', async () => {
  const ways = {
    twice: (text: string) => text.replaceAll('"', '""'),
    mysql: (text: string) => text.replace(/["\\]/g, '\\$&'),
    spark: (text: string) => text.replace(/\\(?="|$)|"/g, '\\$&'),
  };
  for (const [name, escaped] of Object.entries(ways)) {
    for (let seed = 1; seed <= 150; seed += 1) {
      const one = dice(seed);
      const [sign, end, isAll] = [one([',', ';', '\t']), one(['\n', '\r\n']), one([true, false])];
      const written = Array.from({ length: one([1, 3, 20]) }, (_, at) => [
        String(at + 10),
        ...Array.from({ length: 3 }, () => one([...WORDS, 'C:\\a "b", c', '\\\\srv\\d "e"'])),
      ]);
      // A quote that is escaped and followed by the sign is what tells them apart.
      written.push(['1', '"a, b"; "c"', 'x', 'y']);
      const quoted = (text: string): string =>
        isAll || /["\\,;\t]/.test(text) ? `"${escaped(text)}"` : text;
      const file = written.map((row) => row.map(quoted).join(sign) + end).join('');
      expect([name, seed, await read(file)]).toEqual([name, seed, written]);
    }
  }
});
