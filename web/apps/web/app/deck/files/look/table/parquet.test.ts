import { expect, test } from '@ultimat3/testing';
import {
  BINARY,
  BOOLEAN,
  branch,
  DOUBLE,
  double,
  FIXED,
  FLOAT,
  flag,
  INT32,
  INT64,
  INT96,
  inBits,
  int32,
  int64,
  leaf,
  meant,
  parquetOf,
  sales,
  struct,
  type Written,
  whole,
} from '../../../../../../../packages/relay/dev/samples/parquet';
import { bookOf, column, leafOf, NONE, number, rowsOf } from '../../../../../test/parquet-file';

const text = (letters: string) => new TextEncoder().encode(letters);

test('the rows of the sample, and beside them its columns', async () => {
  const file = sales();
  expect((await bookOf(file)).map(({ name }) => name)).toEqual(['Rows', 'Columns']);
  const rows = await leafOf(file, 'Rows');
  expect(rows.columns).toEqual(['id', 'sold_at', 'city', 'total', 'share', 'is_new']);
  expect([rows.size, rows.more]).toEqual([1200, false]);
  expect(rows.note).toBe('Not shown here: tags (many values in one row).');
  expect(await rows.rows(0, 2)).toEqual([
    [
      number('1'),
      number('2026-03-01 00:00:00Z'),
      NONE,
      number('19.99'),
      number('0.0'),
      { text: 'true' },
    ],
    [
      ...[number('2'), number('2026-03-01 01:00:00Z'), { text: 'Paris' }, number('20.36')],
      ...[number('0.125'), { text: 'false' }],
    ],
  ]);
  // The first of them by hand, and of all of them the days, the cities and what is new by their number.
  const [, , ...next] = await rowsOf(rows, 0, 5);
  expect(next).toEqual([
    ['3', '2026-03-01 02:00:00Z', 'Oslo', '20.73', '0.25', 'false'],
    ['4', '2026-03-01 03:00:00Z', 'New York', '21.10', '0.375', 'true'],
    ['5', '2026-03-01 04:00:00Z', 'Köln', '21.47', '0.5', 'false'],
  ]);
  const cities = ['Köln', 'Paris', 'Oslo', 'New York'];
  expect(
    (await rowsOf(rows)).map(([id, , city, , share, isNew]) => [id, city, share, isNew]),
  ).toEqual(
    Array.from({ length: 1200 }, (_, at) => [
      ...[String(at + 1), at % 7 === 0 ? 'NULL' : (cities[at % 4] ?? '')],
      ...[at % 8 === 0 ? '0.0' : String((at % 8) / 8), String(at % 3 === 0)],
    ]),
  );
  // In the second group of rows, and over the end of the first.
  expect((await rowsOf(rows, 998, 1003)).map(([id]) => id)).toEqual([
    '999',
    '1000',
    '1001',
    '1002',
    '1003',
  ]);
  const columns = await leafOf(file, 'Columns');
  expect([columns.columns, columns.note]).toEqual([
    ['Column', 'Type', 'Packed with', 'Size'],
    'The file has 1,200 rows.',
  ]);
  expect((await rowsOf(columns)).map((row) => row.slice(0, 3))).toEqual([
    ['id', 'int64', 'Snappy'],
    ['sold_at', 'timestamp(µs, UTC)', 'Snappy'],
    ['city', 'string', 'gzip'],
    ['total', 'decimal(9, 2)', ''],
    ['share', 'double', ''],
    ['is_new', 'boolean', ''],
    ['tags', 'list<string>', ''],
  ]);
});

test('each kind of value is shown as it is meant', async () => {
  const unit = (nth: number, isUtc: boolean) => ({
    1: flag(isUtc),
    2: struct({ [nth]: struct({}) }),
  });
  const kinds: readonly (readonly [Omit<Written, 'name' | 'values'>, Uint8Array, string])[] = [
    [{ type: INT32 }, int32(-7), '-7'],
    [{ type: INT32, as: { 6: whole(13) } }, int32(-1), '4294967295'],
    [{ type: INT64 }, int64(-(2n ** 63n)), '-9223372036854775808'],
    [
      { type: INT64, as: meant(10, { 1: [3, Uint8Array.of(64)], 2: flag(false) }) },
      int64(-1n),
      '18446744073709551615',
    ],
    [{ type: INT32, as: meant(6) }, int32(-1), '1969-12-31'],
    [{ type: INT32, as: { 6: whole(6) } }, int32(2_000_000_000), '2000000000'],
    [{ type: INT32, as: meant(7, unit(1, true)) }, int32(3_723_004), '01:02:03.004'],
    [{ type: INT64, as: meant(7, unit(3, true)) }, int64(-1n), '-1'],
    [{ type: INT64, as: meant(8, unit(1, false)) }, int64(-1n), '1969-12-31 23:59:59.999'],
    [
      { type: INT64, as: meant(8, unit(3, true)) },
      int64(1_000_000_001n),
      '1970-01-01 00:00:01.000000001Z',
    ],
    [{ type: INT64, as: { 6: whole(10) } }, int64(2n ** 62n), '148108-07-06 14:00:27.387904Z'],
    [{ type: INT64, as: { 6: whole(9) } }, int64(2n ** 62n), '4611686018427387904'],
    [{ type: INT32, as: { 6: whole(5), 7: whole(3), 8: whole(9) } }, int32(-5), '-0.005'],
    [
      { type: FIXED, as: { 2: whole(3), ...meant(5, { 1: whole(1), 2: whole(5) }) } },
      Uint8Array.of(0xff, 0xff, 0x85),
      '-12.3',
    ],
    [{ type: BINARY, as: { 6: whole(5), 7: whole(0) } }, Uint8Array.of(1, 0), '256'],
    // More digits behind the point than any program has.
    [{ type: INT32, as: { 6: whole(5), 7: whole(2_000_000_000) } }, int32(5), '5'],
    [{ type: FLOAT }, new Uint8Array(Float32Array.of(0.1).buffer), '0.1'],
    [{ type: FLOAT }, new Uint8Array(Float32Array.of(16_777_216).buffer), '16777216.0'],
    [{ type: DOUBLE }, double(Number.NaN), 'NaN'],
    [{ type: DOUBLE }, double(-Infinity), '-Inf'],
    // 12 hours into the first day of 1970, as Impala counts days; and as Spark cuts its own to 64 bits.
    [
      { type: INT96 },
      Uint8Array.of(...int64(43_200_000_000_001n), ...int32(2_440_588)),
      '1970-01-01 12:00:00.000000001',
    ],
    [
      { type: INT96 },
      Uint8Array.of(...int64(-32_509_551_616_000n), ...int32(-105_862_232)),
      '9089380393200000000000',
    ],
  ];
  for (const [kind, value, shown] of kinds) {
    expect([shown, await column({ ...kind, values: [value] })]).toEqual([shown, [number(shown)]]);
  }
  const uuid = Uint8Array.from({ length: 16 }, (_, at) => at * 17);
  expect(await column({ type: FIXED, as: { 2: whole(16), ...meant(14) }, values: [uuid] })).toEqual(
    [{ text: '00112233-4455-6677-8899-aabbccddeeff' }],
  );
});

test('a number of two bytes is one, with as few digits as tell it from the others', async () => {
  const kind = { type: FIXED, as: { 2: whole(2), ...meant(15) } };
  for (const [bits, shown] of [
    ...[[0x4248, '3.14'] as const, [0xc248, '-3.14'] as const, [0x3c00, '1.0'] as const],
    ...[[0x2e66, '0.1'] as const, [0x7bff, '65500.0'] as const, [0x0001, '6.0e-08'] as const],
    ...[[0x0400, '6.104e-05'] as const, [0x0000, '0.0'] as const, [0x7c00, 'Inf'] as const],
    ...[[0x2000, '0.007813'] as const, [0xfc00, '-Inf'] as const, [0x7e00, 'NaN'] as const],
  ]) {
    const values = [Uint8Array.of(bits & 255, bits >> 8)];
    expect([bits, await column({ ...kind, values })]).toEqual([bits, [number(shown)]]);
  }
  const columns = await leafOf(parquetOf([{ name: 'a', ...kind, values: [] }]), 'Columns');
  expect((await rowsOf(columns))[0]?.[1]).toBe('float16');
});

test('what this reader does not know is shown as its bytes, and not as what these look like', async () => {
  const values = [text('HB')];
  const bytes = { text: '2B: 48 42', is: 'bytes' as const };
  // BSON by its new and by its old number, a stretch of time, and one that there is none of yet.
  for (const as of [meant(13), { 6: whole(20) }, { 6: whole(21) }, meant(99)]) {
    expect([as, await column({ type: BINARY, as, values })]).toEqual([as, [bytes]]);
  }
  expect(await column({ type: FIXED, as: { 2: whole(2), ...meant(99) }, values })).toEqual([bytes]);
  // A time in parts of a second that nobody has heard of is the plain number, and says no more.
  const strange = meant(8, { 1: flag(true), 2: struct({ 9: struct({}) }) });
  const file = parquetOf([{ name: 'a', type: INT64, as: strange, values: [int64(5n)] }]);
  expect(await rowsOf(await leafOf(file, 'Rows'))).toEqual([['5']]);
  expect((await rowsOf(await leafOf(file, 'Columns')))[0]?.[1]).toBe('int64');
  // Nor are the parts of something that is not known known by themselves.
  const schema = [branch('v', 1, meant(16)), leaf({ name: 'value', type: BINARY })];
  const parts = parquetOf([{ name: 'value', type: BINARY, values, depth: 2 }], { schema, top: 1 });
  expect(await (await leafOf(parts, 'Rows')).rows(0, 1)).toEqual([[bytes]]);
});

test('a text is one also where nobody says so, and what is none is shown as bytes', async () => {
  const said = await column({
    type: BINARY,
    values: [
      text('größe\n'),
      Uint8Array.of(0, 1),
      Uint8Array.of(0xff),
      text(''),
      text('a\u202eb'),
      undefined,
    ],
  });
  expect(said).toEqual([
    ...[{ text: 'größe\n' }, { is: 'bytes', text: '2B: 00 01' }, { is: 'bytes', text: '1B: ff' }],
    ...[{ text: '' }, { text: 'ab' }, NONE],
  ] as typeof said);
  // Of a long one the beginning, also where the last letter that is read of it is parted.
  for (const as of [{}, meant(1)]) {
    const [exact, longer, wide] = await column({
      ...{ type: BINARY, as },
      values: [text('a'.repeat(10_000)), text('b'.repeat(10_001)), text(`a${'字'.repeat(20_000)}`)],
    });
    expect([exact?.isCut, exact?.text.length]).toEqual([undefined, 10_000]);
    expect([longer?.isCut, longer?.text.length]).toEqual([true, 10_000]);
    expect([wide?.isCut, wide?.text]).toEqual([true, `a${'字'.repeat(9_999)}`]);
  }
  // Said to be one, it stays one whatever is in it.
  expect(
    await column({ type: BINARY, as: meant(12), values: [Uint8Array.of(0x7b, 0xff)] }),
  ).toEqual([{ text: '{\ufffd' }]);
});

test('however the values are packed and wherever a page ends, they are the same', async () => {
  const values = Array.from({ length: 50 }, (_, at) =>
    at % 5 === 3 ? undefined : text(`no. ${at % 9}`),
  );
  const shown = values.map((value) =>
    value === undefined ? NONE : { text: new TextDecoder().decode(value) },
  );
  for (const codec of [0, 1, 2]) {
    for (const isByWords of [true, false]) {
      for (const isSecond of [true, false]) {
        for (const per of [1, 7, 50]) {
          const how = { codec, isByWords, isSecond, per };
          expect([how, await column({ type: BINARY, values, ...how }, 23)]).toEqual([how, shown]);
        }
      }
    }
  }
  const yes = values.map((value, at) => value && Uint8Array.of(at % 2));
  const said = yes.map((value) => (value === undefined ? NONE : { text: String(value[0] === 1) }));
  for (const isSecond of [true, false])
    expect(await column({ type: BOOLEAN, values: yes, isSecond })).toEqual(said);
  // A page of nothing, for which some write not even how it would be packed.
  expect(
    await column({
      type: INT32,
      codec: 1,
      isSecond: true,
      values: [undefined, undefined],
      other: [0, new Uint8Array()],
    }),
  ).toEqual([NONE, NONE]);
});

test('what a page says of itself counts: that it is not packed, and what stands before its values', async () => {
  const values = [...['a', 'b'].map(text), undefined];
  const shown = [{ text: 'a' }, { text: 'b' }, NONE];
  const page = { type: BINARY, values, codec: 1, isSecond: true };
  expect(await column({ ...page, said: { isLoose: true } })).toEqual(shown);
  // Some say also of such a column how often each value is there: three times once.
  expect(await column({ ...page, said: { others: Uint8Array.of(6, 0) } })).toEqual(shown);
});

test('yes and no can be written as small numbers', async () => {
  const runs = inBits([1, 0, 1], 1);
  const other = [3, Uint8Array.of(runs.length, 0, 0, 0, ...runs)] as const;
  const values = [1, 0, 1].map((is) => Uint8Array.of(is));
  for (const isSecond of [true, false]) {
    expect(await column({ type: BOOLEAN, values, other, isSecond })).toEqual([
      { text: 'true' },
      { text: 'false' },
      { text: 'true' },
    ]);
  }
});

test('what stands in another one is a column too, and missing where that is missing', async () => {
  const values = [undefined, undefined, ...['Oslo', 'Köln'].map(text), undefined];
  const flat = [
    { name: 'city', type: BINARY, as: meant(1), values, depth: 2 },
    {
      name: 'zip',
      type: INT32,
      values: values.map((city) => city && int32(city.length)),
      depth: 2,
    },
  ];
  const [city, zip] = flat.map((one) => leaf(one));
  if (city === undefined || zip === undefined) return expect.unreachable('there are two');
  for (const isSecond of [true, false]) {
    const file = parquetOf(
      flat.map((one) => ({ ...one, isSecond })),
      { schema: [branch('address', 2), city, zip], top: 1 },
    );
    const table = await leafOf(file, 'Rows');
    expect([table.columns, await rowsOf(table)]).toEqual([
      ['address.city', 'address.zip'],
      [
        ['NULL', 'NULL'],
        ['NULL', 'NULL'],
        ['Oslo', '4'],
        ['Köln', '5'],
        ['NULL', 'NULL'],
      ],
    ]);
  }
});

test('the type of a column says all that is in it, as far as it is short', async () => {
  const [many, group] = [{ 3: whole(2) }, (inside: number, more = {}) => branch('g', inside, more)];
  const word = leaf({ name: 'key', type: BINARY, as: meant(1) });
  const count = leaf({ name: 'count', type: INT32 });
  const types: readonly (readonly [string, readonly ReturnType<typeof leaf>[]])[] = [
    ['list<string>', [group(1, meant(3)), group(1, many), word]],
    // As it was written before there was a rule: what is repeated is the value itself.
    ['list<int32>', [group(1, { 6: whole(3) }), leaf({ name: 'array', type: INT32 }, 2)]],
    ['list<struct<key: string, count: int32>>', [group(1, meant(3)), group(2, many), word, count]],
    ['list<int32>', [leaf({ name: 'count', type: INT32 }, 2)]],
    // One part in what is repeated is the value, unless its name says that all of it is one, or there can
    // be many of it: https://github.com/apache/parquet-format/blob/master/LogicalTypes.md#backward-compatibility-rules
    ['list<int32>', [group(1, meant(3)), branch('bag', 1, many), count]],
    ['list<struct<count: int32>>', [group(1, meant(3)), branch('array', 1, many), count]],
    ['list<struct<count: int32>>', [group(1, meant(3)), branch('g_tuple', 1, many), count]],
    ['list<int32>', [group(1, meant(3)), branch('h_tuple', 1, many), count]],
    [
      'list<struct<count: list<int32>>>',
      [group(1, meant(3)), branch('bag', 1, many), leaf({ name: 'count', type: INT32 }, 2)],
    ],
    ['map<string, int32>', [group(1, meant(2)), group(2, many), word, count]],
    [
      'map<string, list<int32>>',
      [group(1, { 6: whole(1) }), group(2, many), word, group(1, meant(3)), group(1, many), count],
    ],
    ['list<struct<key: string>>', [group(1, many), word]],
    ['struct<>', [group(0)]],
  ];
  for (const [type, schema] of types) {
    const leaves = schema.length;
    const file = parquetOf(
      Array.from({ length: leaves }, () => ({ name: 'x', type: INT32, values: [int32(1)] })),
      { schema: [...schema, leaf({ name: 'last', type: INT32 })], top: 2 },
    );
    const rows = await rowsOf(await leafOf(file, 'Columns'));
    expect(rows.map((row) => row[1])).toEqual([type, 'int32']);
  }
  // A thing of a hundred parts, whose names are long and turn the direction of a text.
  const parts = Array.from({ length: 100 }, (_, at) =>
    leaf({ name: `\u202epart ${at} ${'x'.repeat(5000)}`, type: INT32 }),
  );
  const wide = [group(1, meant(3)), group(1, many), group(100), ...parts];
  const [[, type = ''] = []] = await rowsOf(
    await leafOf(parquetOf([], { schema: wide, top: 1 }), 'Columns'),
  );
  expect([type.slice(0, 19), type.length, type.includes('\u202e')]).toEqual([
    'list<struct<part 0 ',
    201,
    false,
  ]);
});
