import { expect, test } from 'bun:test';
import { inflateRawSync } from 'node:zlib';
import { markup } from './hostile';
import { budget } from './office';

/** The parts of a zip that was made here: each head stands before its bytes. */
const partsOf = (bytes: Uint8Array): Readonly<Record<string, string>> => {
  const data = new DataView(bytes.buffer);
  const parts: Record<string, string> = {};
  for (let at = 0; data.getUint32(at, true) === 0x04034b50; ) {
    const [packed, name] = [data.getUint32(at + 18, true), data.getUint16(at + 26, true)];
    const from = at + 30 + name;
    const called = Buffer.from(bytes.subarray(at + 30, from)).toString();
    parts[called] = inflateRawSync(bytes.subarray(from, from + packed)).toString();
    at = from + packed;
  }
  return parts;
};

test('the budget has three sheets, one of them hidden, and every string a cell names', () => {
  const parts = partsOf(budget());
  const book = parts['xl/workbook.xml'] ?? '';
  expect([...book.matchAll(/<sheet name="([^"]*)"/g)].map(([, name]) => name)).toEqual([
    'Budget 2026',
    'Spending',
    'Rates',
  ]);
  expect(book).toContain('name="Rates" sheetId="3" state="hidden"');
  const strings = (parts['xl/sharedStrings.xml'] ?? '').split('<si>').length - 1;
  const [first = '', second = '', third = ''] = [1, 2, 3].map(
    (nth) => parts[`xl/worksheets/sheet${nth}.xml`],
  );
  const named = [...`${first}${second}${third}`.matchAll(/t="s"><v>(\d+)/g)].map(([, at]) =>
    Number(at),
  );
  expect(Math.max(...named)).toBe(strings - 1);
  expect(first).toContain('<f>SUM(B4:B7)</f><v>127700</v>');
  expect(first).toContain('<mergeCell ref="A1:E1"/>');
  // 31 December 1899 is a 1, and 1 March 2026 a 46082.
  expect(first).toContain(`<c r="E4" s="3"><v>${46_082 + 27}</v></c>`);
  expect(second).toContain('t="inlineStr"');
  expect(third).toContain('#DIV/0!');
});

test('the one that means no good is a workbook as well: its markup is written as text', () => {
  const parts = partsOf(markup());
  expect(parts['xl/sharedStrings.xml']).toContain('<t>&lt;script>ran = true&lt;/script></t>');
  expect(Object.values(parts).join('')).not.toContain('<script');
});
