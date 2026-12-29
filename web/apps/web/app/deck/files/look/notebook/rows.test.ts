// The cells of a table from its HTML, as words; and what is no plain table.
import { expect, test } from '@ultimat3/testing';
import { stopwatch } from '../../../../../test/stopwatch';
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
    <th COLSPAN='0'>b</th><th colspan="x">c</th></tr><tr><td>1</td><td>2<tr><td>3</table>`;
  const [row] = rowsIn(html)?.rows ?? [];
  expect(row?.map(({ text, across, down }) => [text, across, down])).toEqual([
    ['a', 2, 3],
    ['b', 1, 1],
    ['c', 1, 1],
  ]);
});

test('a size counts as an attribute of its own, in all ways to write one, and nowhere else', () => {
  const sizeOf = (tag: string) => {
    const [first, second] =
      rowsIn(`<table><tr>${tag}a</td><td>b<tr><td>c<tr><td>d</table>`)?.rows[0] ?? [];
    return [tag, first?.text, first?.across, first?.down, second?.text];
  };
  for (const [tag, across, down] of [
    // In the value of another, and at the end of another name.
    [`<td title="colspan=300">`, 1, 1],
    [`<td title='a colspan="300" rowspan=9'>`, 1, 1],
    [`<td title=colspan=300>`, 1, 1],
    [`<td title="a" data-colspan="300" data-rowspan=9>`, 1, 1],
    [`<td xcolspan=300 colspan2=300 colspan-a=300 col span=300>`, 1, 1],
    [`<td title = "a>b" colspan=2>`, 2, 1],
    // A blank that HTML does not know as one parts nothing.
    [`<td title=a\u00a0colspan=300>`, 1, 1],
    [`<td title="a"colspan="2"rowspan='3'>`, 2, 3],
    [`<td/colspan=2/rowspan=3>`, 2, 1],
    [`<td = colspan=2>`, 2, 1],
    [`<TD COLSPAN\n=\t"2" RowSpan = 3 >`, 2, 3],
    [`<td colspan=" +2 columns" rowspan='&#51;'>`, 2, 3],
    // The first of two, also when it says nothing.
    [`<td colspan=2 colspan=300 COLSPAN="4">`, 2, 1],
    [`<td colspan colspan=300 rowspan= rowspan=9>`, 1, 1],
    [`<td colspan="" rowspan="-3">`, 1, 1],
    // What is no quote ends no tag: a browser reads all of these to their first `>`.
    [`<td =">`, 1, 1],
    [`<td title=a=">`, 1, 1],
    [`<td title=="a>`, 1, 1],
    [`<td a"="b>" colspan=2>`, 2, 1],
  ] as const) {
    expect(sizeOf(tag)).toEqual([tag, 'a', across, down, 'b']);
  }
  // Of one that says more than there can be the browser would make a page of its own.
  expect(rowsIn(`<table><td colspan=${'9'.repeat(400)}>1</table>`)).toBeUndefined();
});

test('a cell ends with its part of the table, and one over no rows is one down to there', () => {
  const downs = (html: string) =>
    rowsIn(`<table>${html}</table>`)?.rows.map((row) => row.map(({ text, down }) => text + down));
  const rest = '<tr><td>b<tr><td>c';
  // All parts are one when they are drawn: further down it would move the cells of the next one.
  for (const [many, down] of [
    ['0', 3],
    ['-0', 3],
    ['2', 2],
    ['9', 3],
    ['', 1],
  ] as const) {
    const cell = `<td rowspan="${many}">a`;
    for (const end of ['</tbody><tr><td>d', '<tbody><tr><td>d', '<tfoot><tr><td>d']) {
      expect([many, downs(`<tbody><tr>${cell}${rest}${end}`)]).toEqual([
        many,
        [[`a${down}`], ['b1'], ['c1'], ['d1']],
      ]);
    }
    expect(downs(`<tr>${cell}${rest}`)?.[0]).toEqual([`a${down}`]);
  }
  expect(downs('<thead><tr><th rowspan=2>a</thead><tr><td>1<td>2')).toEqual([['a1'], ['11', '21']]);
  // A row in which there is only one from above counts, one with nothing at all does not.
  expect(downs('<tr></tr><tr><td rowspan=2>a<td>b<tr></tr><tr></tr><tr><td>c')).toEqual([
    ['a2', 'b1'],
    [],
    ['c1'],
  ]);
  const long = `<tr>${'<td rowspan=0>1'.repeat(100)}${'<tr><td>1'.repeat(300)}`;
  expect(downs(long)).toBeUndefined();
});

// Compared with Chrome's own parser over 40,000 tables put together of such pieces.
test('a row and a cell begin and end where a browser has them', () => {
  for (const [html, rows] of [
    // Without a row a cell begins one: in each part, and after one that has ended.
    ['<tbody><td>a</tbody><tbody><td>b</tbody>', [['a'], ['b']]],
    ['<tr><td>a</tr><td>b<td>c', [['a'], ['b', 'c']]],
    ['<tr><td>a<tfoot><td>b<thead><td>c', [['a'], ['b'], ['c']]],
    // The end of what is not open ends nothing.
    ['<th>a</td>b</th><td>c</th>d', [['*ab', 'cd']]],
    ['<tbody><td>a</tfoot>b</thead>c<td>d', [['abc', 'd']]],
    ['<td>a</tbody>b<td>c', [['a'], ['c']]],
    ['</tr></td><td>a', [['a']]],
    // A name that only begins like one of a table's.
    ['<td><tbody-label>North</tbody-label><tr-x>y</tr-x><td>b', [['Northy', 'b']]],
    ['<td>a<style>x</styles>y</style >b', [['ab']]],
    ['<td>a<caption>b</caption><td>c', [['a'], ['c']]],
  ] as (readonly [string, string[][]])[]) {
    expect([html, cells(`<table>${html}</table>`)]).toEqual([html, rows]);
  }
});

test('a tag of megabytes is gone through once', () => {
  const most = 1_900_000;
  for (const part of [
    ' ',
    '/',
    '=',
    '"',
    "'",
    ' a',
    ' a=',
    ' a =',
    ` a="" `,
    ' colspan',
    '= "',
    'a',
  ]) {
    const tag = `<td${part.repeat(Math.floor(most / part.length))}`;
    const spent = stopwatch();
    rowsIn(`<table>${tag}>1</table>`);
    rowsIn(`<table>${tag}" ' >1</table>`);
    expect([part, spent() < 1000]).toEqual([part, true]);
  }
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
    '<table><tr><td><template><template></template>hidden</template>a</td></tr></table>',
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
  const down = '<tr><td rowspan=300>1'.repeat(200);
  expect(rowsIn(`<table>${down}</table>`)).toBeUndefined();
  // As large as it is, and not as it says: there is nothing below it.
  expect(rowsIn(`<table><tr>${'<td rowspan=30000>1'.repeat(100)}</table>`)?.rows[0]).toHaveLength(
    100,
  );
  expect(rowsIn(`<table>${'<td>1'.repeat(200)}</table>`)?.rows[0]?.length).toBe(200);
  expect(rowsIn(`<table>${'<td>1'.repeat(201)}</table>`)).toBeUndefined();
  expect(rowsIn(`<table><td>1<td colspan=200>1</table>`)).toBeUndefined();
  // By its letters: megabytes around one small table are not gone through.
  const around = (letters: number) => `<table><td${' '.repeat(letters)}>1</table>`;
  expect(rowsIn(around(1_900_000))?.rows.length).toBe(1);
  expect(rowsIn(around(2_000_000))).toBeUndefined();
});
