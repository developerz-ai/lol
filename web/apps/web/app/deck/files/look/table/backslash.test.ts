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
