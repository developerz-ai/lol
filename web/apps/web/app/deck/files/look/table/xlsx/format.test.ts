import { expect, test } from '@ultimat3/testing';
import { daysOf } from './date';
import { formatOf, general, knownFormat } from './format';

const shown = (pattern: string, value: number, is1904 = false): string =>
  formatOf(pattern, is1904).show(value);

/** Each pattern with numbers and what stands for them. */
const each = (rows: readonly (readonly [string, ...(readonly [number, string])[]])[]): void => {
  for (const [pattern, ...pairs] of rows) {
    for (const [value, text] of pairs) {
      expect([pattern, value, shown(pattern, value)]).toEqual([pattern, value, text]);
    }
  }
};

test('a pattern that is not read leaves the plain number, and one of a date a date', () => {
  each([
    ['[<100]0.0;0', [5, '5'], [-5, '-5']],
    ['# ?/?', [0.5, '0.5'], [-0.5, '-0.5']],
    ['000-00-0000', [123456789, '123456789']],
    ['##0.0E+0', [12345, '12345']],
    ['0.0 x', [1.25, '1.25']],
    ['E+00', [1.25, '1.25']],
    // Only the part that is not read.
    ['0.0;# ?/?', [0.5, '0.5'], [-0.25, '-0.25']],
    ['0'.repeat(300), [7, '7']],
    ['', [7, '7']],
    ['0.00', [1e21, '1E+21'], [-1e300, '-1E+300']],
    ['yyyy-mm-dd b', [45296, '2024-01-05'], [45296.75, '2024-01-05 18:00:00']],
    ['h:mm 0', [0.75, '18:00:00']],
    ['h:mm:ss.0000', [45296.75, '2024-01-05 18:00:00']],
    // Days that there are none of.
    ['yyyy-mm-dd', [-1, '-1'], [2_958_466, '2958466'], [1e300, '1E+300']],
  ]);
});

test('without a pattern a number has fifteen digits and no noise', () => {
  const numbers = [0.1 + 0.2, 1234567.891, 1 / 3, -0, 1e21, 1.5e-7, 123456789012, 1e-300];
  expect(numbers.map(general)).toEqual([
    ...['0.3', '1234567.891', '0.333333333333333', '0', '1E+21', '1.5E-07', '123456789012'],
    '1E-300',
  ]);
});

test('amounts have their places, their thousands and the signs around them', () => {
  each([
    // As people round: the nearest number to 1.005 that a computer has is below it.
    ['0.00', [1.005, '1.01'], [2.675, '2.68'], [0.285, '0.29'], [-1.5, '-1.50'], [0, '0.00']],
    ['0', [0.5, '1'], [1.4999, '1'], [1e15, '1000000000000000']],
    ['#,##0', [999, '999'], [1000, '1,000'], [-1234567.5, '-1,234,568']],
    ['#,##0.00', [1234.5, '1,234.50']],
    ['0.0#', [1, '1.0'], [1.25, '1.25'], [1.206, '1.21']],
    ['#.##', [0.5, '.5'], [12, '12.']],
    ['.00', [0.5, '.50']],
    ['#,###', [0, ''], [12345, '12,345']],
    ['00000', [1234, '01234']],
    ['0,000.0', [7, '0,007.0']],
    ['0%', [0.07, '7%'], [0.285, '29%'], [1.005, '101%']],
    ['0.0 %', [-0.125, '-12.5 %']],
    ['0.0,,"M"', [1_250_000, '1.3M']],
    ['#,##0,', [1_234_567, '1,235']],
    ['0.00E+00', [1234.5, '1.23E+03'], [0.00012, '1.20E-04']],
    ['0E-0', [5e10, '5E10'], [5e-10, '5E-10']],
    ['0.00E+00', [1.005, '1.01E+00'], [9.995, '1.00E+01'], [0, '0.00E+00']],
    ['[$€-407] #,##0.00', [1234.5, '€ 1,234.50']],
    ['#,##0.00 [$lei-418]', [2, '2.00 lei']],
    ['£#,##0', [-1234, '-£1,234']],
    ['0\\ "k\\g"', [5, '5 k\\g']],
    ['General" km"', [1.5, '1.5 km'], [-1.5, '-1.5 km']],
    ['"n/a"', [5, 'n/a']],
  ]);
});

test('however many places a pattern asks for, the number is there and has no noise', () => {
  for (const many of [15, 20, 21, 99, 100, 101, 249]) {
    const places = '0'.repeat(many);
    each([
      [`0.${places}E+00`, [0.1, `1.${places}E-01`], [-1.25, `-1.25${places.slice(2)}E+00`]],
      [`0.${'#'.repeat(many)}E+00`, [0, `0.${places}E+00`]],
      [`0E+${places}`, [5, `5E+${places}`]],
      [`0.${places}`, [0, `0.${places}`]],
      [places, [7, '7'.padStart(many, '0')]],
      [`[${'h'.repeat(many)}]:mm`, [1, `${'24'.padStart(many, '0')}:00`]],
      [`ss.${places}`, [45296.75, '2024-01-05 18:00:00']],
    ]);
    // Beyond what a browser counts to: the plain number.
    expect(Number(shown(`0.${places}`, 1.25))).toBe(1.25);
  }
});

test('below zero, at zero and in text it can be another one', () => {
  const accounts = '_(* #,##0.00_);_(* (#,##0.00);_(* "-"??_);_(@_)';
  each([
    ['#,##0.00;[Red]-#,##0.00', [1.5, '1.50'], [-1.5, '-1.50'], [0, '0.00']],
    ['0;(0);"none"', [1, '1'], [-1, '(1)'], [0, 'none']],
    [accounts, [1234.5, '1,234.50'], [-1234.5, '(1,234.50)'], [0, '-']],
    ['0.0;@', [-1, '-1.0'], [0, '0.0']],
    ['0;-0;;@', [0, ''], [3, '3']],
    [';;;', [5, ''], [-5, '']],
    ['0";"0', [5, '5']],
    ['0";"', [5, '5;'], [-5, '-5;']],
  ]);
  expect(formatOf('@', false)).toMatchObject({ isText: true, isDate: false });
  expect(formatOf('0;@', false).isText).toBe(false);
});

/** What Excel offers for numbers, currencies and accounts, with what of `-1234.5` it shows in red. */
const NEGATIVES: readonly (readonly [pattern: string, shown: string])[] = [
  ['0.00', '-1234.50'],
  ['0.00;[Red]0.00', '-1234.50'],
  ['0.00_);(0.00)', '(1234.50)'],
  ['0.00_);[Red](0.00)', '(1234.50)'],
  ['0.00_ ;[Red]\\-0.00\\ ', '-1234.50'],
  ['#,##0.00', '-1,234.50'],
  ['#,##0.00;[Red]#,##0.00', '-1,234.50'],
  ['#,##0.00;[Red]-#,##0.00', '-1,234.50'],
  ['#,##0.00_);(#,##0.00)', '(1,234.50)'],
  ['#,##0.00_);[Red](#,##0.00)', '(1,234.50)'],
  ['#,##0;[Red]#,##0', '-1,235'],
  ['$#,##0.00', '-$1,234.50'],
  ['$#,##0.00;[Red]$#,##0.00', '-$1,234.50'],
  ['$#,##0.00_);($#,##0.00)', '($1,234.50)'],
  ['$#,##0.00_);[Red]($#,##0.00)', '($1,234.50)'],
  ['"$"#,##0.00;[Red]"$"#,##0.00', '-$1,234.50'],
  ['"$"#,##0.00_);[Red]\\("$"#,##0.00\\)', '($1,234.50)'],
  ['[$$-409]#,##0.00;[Red][$$-409]#,##0.00', '-$1,234.50'],
  ['[$£-809]#,##0.00;[Red]-[$£-809]#,##0.00', '-£1,234.50'],
  ['#,##0.00\\ [$€-407];[Red]#,##0.00\\ [$€-407]', '-1,234.50 €'],
  ['#,##0.00\\ "€";[Red]\\-#,##0.00\\ "€"', '-1,234.50 €'],
  ['[$€-2]\\ #,##0.00;[Red][$€-2]\\ #,##0.00', '-€ 1,234.50'],
  ['_($* #,##0.00_);_($* \\(#,##0.00\\);_($* "-"??_);_(@_)', '$(1,234.50)'],
  ['_-$* #,##0.00_-;\\-$* #,##0.00_-;_-$* "-"??_-;_-@_-', '-$1,234.50'],
  ['_-* #,##0.00\\ "€"_-;\\-* #,##0.00\\ "€"_-;_-* "-"??\\ "€"_-;_-@_-', '-1,234.50 €'],
];

test('a number below zero never looks like one above it where Excel says so by a colour', () => {
  for (const [pattern, text] of NEGATIVES) {
    expect([pattern, shown(pattern, -1234.5)]).toEqual([pattern, text]);
    expect([pattern, /[-(]/.test(shown(pattern, 1234.5))]).toEqual([pattern, false]);
  }
  each([
    ['0%;[Red]0%', [-0.5, '-50%'], [0.5, '50%']],
    ['0.0E+00;[RED]0.0E+00', [-1234.5, '-1.2E+03']],
    ['General;[Color 3]General', [-1.5, '-1.5']],
    ['[Blue]0;[Color10]0', [-5, '-5'], [5, '5']],
    // The first in a colour and not the second says as much.
    ['[Blue]0;0', [-5, '-5'], [5, '5']],
    // Words that both have are no sign, whatever stands in them; one that only the second has is.
    ['"USD-"0;[Red]"USD-"0', [-5, '-USD-5'], [5, 'USD-5']],
    ['"USD-"0;[Red]"USD-"-0', [-5, 'USD--5']],
    ['"(net) "0;[Red]"(net) "0', [-5, '-(net) 5'], [5, '(net) 5']],
    ['"(net) "0;[Red]("(net) "0)', [-5, '((net) 5)']],
    ['0" A-B";[Red]0" C-D"', [-5, '-5 C-D']],
    ['[Green]▲0%;[Red]▼0%', [-0.5, '▼50%'], [0.5, '▲50%']],
    ['[Blue]+0;[Red]0', [-5, '-5'], [5, '+5']],
    // With a third part, and a fourth: what these are in, says nothing of the second.
    ['0.0;[Red]0.0;"none"', [-5, '-5.0'], [0, 'none'], [5, '5.0']],
    ['0.0;[Red]0.0;[Blue]0;@', [-5, '-5.0'], [0, '0'], [5, '5.0']],
    ['0.0;[Red]0.0;;[Green]@', [-5, '-5.0'], [0, '']],
    ['0;0;[Red]0;[Red]@', [-5, '5']],
    // Signs that others write, and blanks as wide as one.
    ['#,##0;[Red]▲#,##0', [-1234, '▲1,234']],
    ['#,##0;[Red]"△ "#,##0', [-1234, '△ 1,234']],
    ['0;[Red]\u22120', [-5, '\u22125']],
    ['0;[Red]0-', [-5, '5-']],
    ['_-* 0_-;[Red]_-* 0_-', [-5, '-5']],
    // Who takes the sign away without a colour means it, as Excel does, and words are no amount.
    ['0;0', [-5, '5'], [5, '5']],
    ['"USD-"0;"USD-"0.0', [-5, 'USD-5.0'], [5, 'USD-5']],
    ['0" CR";0" DR"', [-5, '5 DR'], [5, '5 CR']],
    ['0;[Red]"loss"', [-5, 'loss']],
    ['0;[Red]', [-5, '']],
    // A condition beside a colour is not read: the plain number, which has its sign.
    ['[Red][<0]0.00;0.00', [-1234.5, '-1234.5'], [1234.5, '1234.5']],
    ['[Blue][>=100]0;[Red][<0]0;0', [-1234.5, '-1234.5'], [5, '5']],
    ['0.00;[Red][<-100]0.00;0', [-1234.5, '-1234.5']],
  ]);
  for (const id of [6, 8, 38, 40]) expect(knownFormat(id, false).show(-5)).toStartWith('(');
});

test('days and times', () => {
  const at = 45296 + 37_200 / 86_400; // 2024-01-05 10:20:00
  each([
    ['yyyy-mm-dd', [at, '2024-01-05'], [36526, '2000-01-01']],
    ['YYYY-MM-DD HH:MM:SS', [at, '2024-01-05 10:20:00']],
    ['d/m/yy', [at, '5/1/24']],
    ['dddd, mmmm dd, yyyy', [at, 'Friday, January 05, 2024']],
    ['[$-409]ddd\\ d\\-mmm\\-yy;@', [at, 'Fri 5-Jan-24']],
    ['mmmmm', [at, 'J']],
    ['yyyy"年"m"月"d"日"', [at, '2024年1月5日']],
    ['[$-411]ggge"年"m"月"', [at, '2024年1月']],
    ['h:mm AM/PM', [at, '10:20 AM'], [0, '12:00 AM'], [0.5, '12:00 PM'], [0.75, '6:00 PM']],
    ['h A/P', [0.75, '6 P']],
    ['hh:mm dd/mm', [at, '10:20 05/01']],
    ['mm:ss', [0.75 + 65 / 86_400, '01:05']],
    ['mm:ss.0', [1.26 / 86_400, '00:01.3']],
    ['ss.000', [1.2345 / 86_400, '01.235']],
    // A part of a second that rounds up is the next minute, hour and day.
    ['yyyy-mm-dd h:mm:ss', [45296.999999, '2024-01-06 0:00:00']],
    ['[h]:mm', [1.5, '36:00'], [0.125, '3:00'], [-0.5, '-0.5']],
    ['[mm]:ss', [1 / 24, '60:00']],
    ['[s]', [1 / 24, '3600']],
  ]);
  expect(formatOf('[h]:mm', false).isDate).toBe(true);
});

test('without a time it is the day that the number is on, with one the day it is rounded to', () => {
  const late = 45296.999999; // 2024-01-05 23:59:59.9
  each([
    ...['yyyy-mm-dd', 'yyyy-mm-dd;@'].map((day) => [day, [late, '2024-01-05']] as const),
    ['dddd d mmmm', [late, 'Friday 5 January'], [45322.999999, 'Wednesday 31 January']],
    ['mmm-yy', [45322.999999, 'Jan-24']],
    ['yyyy', [2_958_465.999999, '9999']],
    // What a sum of times is off by is no day.
    ['yyyy-mm-dd', [45295.99999999999, '2024-01-05'], [45295.9999999, '2024-01-04']],
    ['yyyy-mm-dd h:mm', [late, '2024-01-06 0:00'], [45296.99999, '2024-01-05 23:59']],
    ['yyyy-mm-dd h AM/PM', [late, '2024-01-06 12 AM']],
    ['d h:mm:ss.0', [late, '5 23:59:59.9'], [45296.9999999, '6 0:00:00.0']],
    ['d ss.000', [late, '5 59.914']],
    // There is none after the last: the plain number.
    ['yyyy-mm-dd h:mm', [2_958_465.999999, '2958465.999999']],
    // Seconds that round up to sixty are a minute, and sixty of these an hour.
    ['[h]:mm', [1.999999, '48:00'], [59.7 / 86_400, '0:01'], [59.4 / 86_400, '0:00']],
    ['[h]:mm:ss', [3599.6 / 86_400, '1:00:00'], [100_000, '2400000:00:00']],
    ['[mm]:ss', [59.7 / 86_400, '01:00'], [3599.6 / 86_400, '60:00']],
    ['mm:ss.0', [59.96 / 86_400, '01:00.0'], [59.94 / 86_400, '00:59.9']],
    ['[ss].00', [59.996 / 86_400, '60.00']],
  ]);
  expect(knownFormat(14, false).show(late)).toBe('2024-01-05');
  expect(shown('yyyy-mm-dd', late - 1462, true)).toBe('2024-01-05');
  expect(shown('yyyy-mm-dd h:mm', late - 1462, true)).toBe('2024-01-06 0:00');
});

test('1900 has a day that never was, and a file can count from 1904', () => {
  each([
    [
      'ddd yyyy-mm-dd',
      ...[[0, 'Sat 1900-01-00'] as const, [1, 'Sun 1900-01-01'] as const],
      ...[[59, 'Tue 1900-02-28'] as const, [60, 'Wed 1900-02-29'] as const],
      ...[[61, 'Thu 1900-03-01'] as const, [2_958_465, 'Fri 9999-12-31'] as const],
    ],
  ]);
  each([
    ['yyyy-mm-dd', [59.999999, '1900-02-28'], [60.5, '1900-02-29'], [60.999999, '1900-02-29']],
    ['m/d h:mm', [0.5, '1/0 12:00'], [59.5, '2/28 12:00'], [60, '2/29 0:00'], [60.5, '2/29 12:00']],
    ['m/d h:mm', [59.999999, '2/29 0:00'], [60.999999, '3/1 0:00'], [61, '3/1 0:00']],
  ]);
  expect(shown('ddd yyyy-mm-dd', 0, true)).toBe('Fri 1904-01-01');
  expect([59.5, 60.5].map((value) => shown('yyyy-mm-dd h', value, true))).toEqual([
    ...['1904-02-29 12', '1904-03-01 12'],
  ]);
  expect(shown('yyyy-mm-dd h:mm', 43_834.5, true)).toBe('2024-01-05 12:00');
  expect(shown('[h]:mm', 1, true)).toBe('24:00');
  expect(shown('yyyy', 2_958_465, true)).toBe('2958465');
});

test('days that are written as such are the same days', () => {
  const pattern = 'yyyy-mm-dd h:mm:ss';
  for (const is1904 of [false, true]) {
    const same = (iso: string) => shown(pattern, daysOf(iso, is1904) ?? -1, is1904);
    expect(same('2024-01-05')).toBe('2024-01-05 0:00:00');
    expect(same('2024-01-05T10:20:30.4Z')).toBe('2024-01-05 10:20:30');
  }
  // On both sides of the day that never was, and on it: some programs write that one as well.
  const early = {
    '1899-12-31T06:00': 0.25,
    '1900-01-01': 1,
    '1900-02-28': 59,
    '1900-02-28T12:00:00': 59.5,
    // The end of a day is the next one, and that is not the day that never was.
    '1900-02-28T24:00:00': 61,
    '1900-02-27T24:00': 59,
    '1900-02-29T24:00': 61,
    '1900-02-29': 60,
    '1900-02-29T12:00': 60.5,
    '1900-03-01': 61,
    '1900-03-01T12:00:00Z': 61.5,
  };
  for (const [iso, days] of Object.entries(early)) {
    expect([iso, daysOf(iso, false), daysOf(iso, true)]).toEqual([iso, days, undefined]);
  }
  expect(shown(pattern, 59.5)).toBe('1900-02-28 12:00:00');
  expect(['1904-01-01', '1904-02-29T12:00', '1904-03-01'].map((iso) => daysOf(iso, true))).toEqual([
    ...[0, 59.5, 60],
  ]);
  expect([daysOf('10:30', false), daysOf('T10:30:00', true)]).toEqual([0.4375, 0.4375]);
  for (const none of ['', 'soon', '2024-13-05', '2024-01-05 and more', '2024-01-05T25:00']) {
    expect([none, daysOf(none, false)]).toEqual([none, undefined]);
  }
  // Days that there are none of, and such as no number stands for.
  for (const none of ['2023-02-29', '2024-04-31', '1900-02-30', '1899-12-30T12:00', '0050-01-01']) {
    expect([none, daysOf(none, false)]).toEqual([none, undefined]);
  }
});

test('some are only named by a number', () => {
  const by = (id: number, value: number) => knownFormat(id, false).show(value);
  expect([0, 1, 2, 4, 9, 10, 11].map((id) => by(id, 1234.5))).toEqual([
    ...['1234.5', '1235', '1234.50', '1,234.50', '123450%', '123450.00%', '1.23E+03'],
  ]);
  expect([14, 15, 20, 21, 22, 46].map((id) => by(id, 45296.4375))).toEqual([
    ...['2024-01-05', '5-Jan-24', '10:30', '10:30:00', '2024-01-05 10:30', '1087114:30:00'],
  ]);
  expect([7, 38, 44].map((id) => by(id, -5))).toEqual(['($5.00)', '(5)', '$(5.00)']);
  // In East Asia; and of one that nobody knows the number stands there.
  expect([by(31, 45296), by(57, 0.5), by(27, -2)]).toEqual(['2024-01-05', '12:00:00', '-2']);
  expect([by(163, 1.5), knownFormat(49, false).isText]).toEqual(['1.5', true]);
});
