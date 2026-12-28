// The cells of a table from its HTML, as words; and what is no plain table.
import { expect, test } from '@ultimat3/testing';
import { rowsIn } from './rows';

/** `*` stands before what is over a column or beside a row. */
const cells = (html: string) =>
  rowsIn(html)?.rows.map((row) => row.map(({ text, isHead }) => `${isHead ? '*' : ''}${text}`));

test('the table of pandas, with what stands under it', () => {
  const html = `<div>
<style scoped>
    .dataframe tbody tr th:only-of-type { vertical-align: middle; }
    .a > b { content: "<td>no</td>" }
</style>
<table border="1" class="dataframe">
  <thead>
    <tr style="text-align: right;">
      <th></th>
      <th>city</th>
      <th>a &lt;b&gt;</th>
    </tr>
  </thead>
  <tbody>
    <tr><th>0</th><td>Köln &amp; <b>Bonn</b></td><td>1.5</td></tr>
    <tr><th>1</th><td>one<br>two &#8364;&#x41;&nbsp;&eacute;&#x110000;</td><td>&lt;script&gt;</td></tr>
  </tbody>
</table>
<p>2 rows × 2 columns</p>
</div>`;
  expect(cells(html)).toEqual([
    ['*', '*city', '*a <b>'],
    ['*0', 'Köln & Bonn', '1.5'],
    ['*1', 'one two €A &eacute;&#x110000;', '<script>'],
  ]);
  expect(rowsIn(html)?.words).toBe('2 rows × 2 columns');
});

test('a cell over several, whatever it says of its size', () => {
  const html = `<table><tr><th colspan="2" rowspan=3 halign="left">a</th>
    <th COLSPAN='0'>b</th><th colspan="x">c</th></tr></table>`;
  const [row] = rowsIn(html)?.rows ?? [];
  expect(row?.map(({ text, across, down }) => [text, across, down])).toEqual([
    ['a', 2, 3],
    ['b', 1, 1],
    ['c', 1, 1],
  ]);
});

test('ends that are left out, letters that are none of a tag, and remarks', () => {
  expect(cells('<table><td>a<td>b<tr><td>c < d<td>e<!-- <td>f --></table>')).toEqual([
    ['a', 'b'],
    ['c < d', 'e'],
  ]);
  expect(
    cells(`<table><tr><td title="a > b" alt='">'>x</td><td don't>y</td></tr></table>`),
  ).toEqual([['x', 'y']]);
});

test('what is decoded is cleaned after that: nothing in a cell is copied and not seen', () => {
  // Pasted into a terminal the first ends its paste mode, and the next row runs.
  const signs = ['\u001b[201~', '\u202e', '\u200b', '\u0000', '\u009b'];
  for (const sign of signs) {
    const code = sign.charCodeAt(0);
    const rest = sign.slice(1);
    for (const written of [sign, `&#${code};${rest}`, `&#x${code.toString(16)};${rest}`]) {
      const html = `<table><tr><td>pip install${written}</td></tr></table><p>a${written}</p>`;
      const { rows, words } = rowsIn(html) ?? expect.unreachable('it is a table');
      expect([rows[0]?.[0]?.text, words]).toEqual([`pip install${rest}`, `a${rest}`]);
    }
  }
  // Half a letter in each of two cells would be one again in what is copied.
  expect(cells('<table><td>&#xd83d;<td>&#xde00;</table>')).toEqual([['\ufffd', '\ufffd']]);
});

test('a script beside it or in it is left out, and never becomes words', () => {
  const html = `<table><tr><td>a<script>alert("</td><td>")</script></td><td onclick="run()">b</td>
    </tr></table><SCRIPT>document.write('<table>')</SCRIPT >`;
  expect(cells(html)).toEqual([['a', 'b']]);
  expect(rowsIn(html)?.words).toBe('');
});

test('whatever is more than one plain table is none', () => {
  const table = '<table><tr><td>a</td></tr></table>';
  expect(rowsIn(table)).toBeDefined();
  for (const html of [
    '',
    'words',
    '<table></table>',
    '<table><tr></tr></table>',
    '<table><tr><td>a',
    '</table><table><tr><td>a',
    `${table}${table}`,
    `<table><tr><td>${table}</td></tr></table>`,
    '<table><tr><td><img src="https://a.example/a.png">a</td></tr></table>',
    '<table><tr><td><input value="a">a</td></tr></table>',
    `${table}<svg><text>The chart</text></svg>`,
    '<table><tr><td>a<svg><rect/></svg></td></tr></table>',
    '<table><tr><td><progress value="5" max="10"></progress></td></tr></table>',
    `<meter value="0.6"></meter>${table}`,
    `${table}<script>`,
    `${table}<!--`,
    `${table}<p>${'a page '.repeat(40)}</p>`,
  ]) {
    expect([html, rowsIn(html)]).toEqual([html, undefined]);
  }
});

test('one that is larger than a page can hold is none, also when it only says so', () => {
  const row = `<tr>${'<td>1'.repeat(10)}`;
  expect(rowsIn(`<table>${row.repeat(1_800)}</table>`)?.rows.length).toBe(1_800);
  expect(rowsIn(`<table>${row.repeat(2_000)}</table>`)).toBeUndefined();
  expect(rowsIn(`<table>${'<tr><td>1'.repeat(10_001)}</table>`)).toBeUndefined();
  expect(rowsIn(`<table><tr><td rowspan=30000>1</table>`)).toBeUndefined();
  expect(rowsIn(`<table>${'<td>1'.repeat(200)}</table>`)?.rows[0]?.length).toBe(200);
  expect(rowsIn(`<table>${'<td>1'.repeat(201)}</table>`)).toBeUndefined();
  expect(rowsIn(`<table><td>1<td colspan=200>1</table>`)).toBeUndefined();
  // By its letters: megabytes around one small table are not gone through.
  const around = (letters: number) => `<table><td${' '.repeat(letters)}>1</table>`;
  expect(rowsIn(around(1_900_000))?.rows.length).toBe(1);
  expect(rowsIn(around(2_000_000))).toBeUndefined();
});
