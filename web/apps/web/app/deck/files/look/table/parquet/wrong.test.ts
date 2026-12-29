// A Parquet file that is wrong, or that says what this reader does not know, shows no value for it: a
// number that is read past an end, stands above what there can be or is rounded looks like any other.
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import {
  BINARY,
  DOUBLE,
  double,
  FIXED,
  FLOAT,
  flag,
  INT32,
  INT64,
  int32,
  int64,
  large,
  leaf,
  list,
  meant,
  parquetOf,
  snappy,
  struct,
  whole,
  words,
} from '../../../../../../../../packages/relay/dev/samples/parquet';
import {
  atOnePlace,
  bookOf,
  column,
  footed,
  leafOf,
  number,
  rowsOf,
  why,
} from '../../../../../../test/parquet-file';

type Fields = Parameters<typeof struct>[0];
const joined = (...parts: readonly Uint8Array[]) => Uint8Array.from(Buffer.concat(parts));
const text = (letters: string) => new TextEncoder().encode(letters);
/** A page with this head, as long as it says or as it is. */
const pageOf = (body: Uint8Array, head: Fields) =>
  joined(struct({ 2: whole(body.length), 3: whole(body.length), ...head })[1], body);
const values = joined(int32(1), int32(2));
/** Of a page of these two: how many, how they are written, and how it is written which are missing. */
const two = { 1: whole(2), 2: whole(0), 3: whole(3) };
const good = pageOf(values, { 1: whole(0), 5: struct(two) });

/** What is said of the one column of such a file, or its cells. */
const seen = async (file: Uint8Array): Promise<readonly string[] | string | undefined> => {
  const book = await bookOf(file).catch((error: unknown) => why(Promise.reject(error)));
  if (typeof book === 'string' || book === undefined) return book;
  const table = await book[0]?.open().catch((error: unknown) => why(Promise.reject(error)));
  if (typeof table === 'string' || table === undefined) return table;
  return book.length === 1 ? table.note : (await rowsOf(table)).flat();
};
const DAMAGED = 'The file has 2 rows. Not shown here: c0 (damaged).';

test('a page has all that a page says of itself, and what it says is so', async () => {
  const read = (pages: Uint8Array, more = {}) => seen(atOnePlace(pages, 1, { rows: 2, ...more }));
  expect(await read(good)).toEqual(['1', '2']);
  const { 1: count, 2: encoding, 3: levels } = two;
  const second = { ...two, 3: count, 4: whole(0), 5: whole(0), 6: whole(0) };
  expect(await read(pageOf(values, { 1: whole(3), 8: struct(second) }))).toEqual(['1', '2']);
  const known = (by: number) =>
    joined(
      pageOf(values, { 1: whole(2), 7: struct({ 1: count, 2: whole(by) }) }),
      // Both of them once, in one bit each.
      pageOf(Uint8Array.of(1, 3, 0b10), { 1: whole(0), 5: struct({ ...two, 2: whole(8) }) }),
    );
  for (const by of [0, 2]) expect(await read(known(by))).toEqual(['1', '2']);
  for (const [name, pages] of Object.entries({
    'no count': pageOf(values, { 1: whole(0), 5: struct({ 2: encoding, 3: levels }) }),
    'no encoding': pageOf(values, { 1: whole(0), 5: struct({ 1: count, 3: levels }) }),
    'no levels': pageOf(values, { 1: whole(0), 5: struct({ 1: count, 2: encoding }) }),
    'no head of its kind': pageOf(values, { 1: whole(0) }),
    'the head of another kind': pageOf(values, { 1: whole(0), 8: struct(second) }),
    'no kind': pageOf(values, { 5: struct(two) }),
    'nothing of its levels': pageOf(values, { 1: whole(3), 8: struct({ 1: count, 4: whole(0) }) }),
    'more rows than the group': pageOf(joined(values, int32(3)), {
      ...{ 1: whole(0), 5: struct({ ...two, 1: whole(3) }) },
    }),
    // As it is not packed both have to be the same.
    'another length than it has': pageOf(values, { 1: whole(0), 2: whole(4), 5: struct(two) }),
  })) {
    expect([name, await read(pages)]).toEqual([name, 'broken']);
  }
  expect(await read(known(5))).toBe('encoded');
  // Packed, it is as long as it says, and not longer; and what is said to be nothing is nothing.
  const three = joined(values, int32(3));
  for (const [codec, body] of [
    [1, snappy(three)],
    [2, new Uint8Array(gzipSync(three))],
  ] as const) {
    const said = (size: number) => pageOf(body, { 1: whole(0), 2: whole(size), 5: struct(two) });
    const found = [12, 8, 0].map((size) => read(said(size), { codec }));
    expect([codec, ...(await Promise.all(found))]).toEqual([codec, ['1', '2'], 'broken', 'broken']);
  }
});

test('what a page has belongs to its column, and is not what stands behind it', async () => {
  // The first page says that it is as long as the two numbers behind it, too.
  const next = joined(int32(7), int32(8));
  const page = struct({ 1: whole(0), 2: whole(8), 3: whole(8), 5: struct(two) })[1];
  const size = (long: number) => ({ rows: 2, place: { 7: large(long) } });
  const file = (long: number) => seen(atOnePlace(joined(page, next), 1, size(long)));
  expect(await file(page.length + 8)).toEqual(['7', '8']);
  expect(await file(page.length + 4)).toBe('broken');
});

test('a column is where the foot says, in this file and before the foot, or it is not read', async () => {
  const read = (more: object) => seen(atOnePlace(good, 1, { rows: 2, ...more }));
  expect(await read({ chunk: { 1: words('') } })).toEqual(['1', '2']);
  expect(await read({ chunk: { 1: words('part-0.parquet') } })).toBe(
    'The file has 2 rows. Not shown here: c0 (in another file).',
  );
  for (const place of [
    ...[
      { 9: large(0) },
      { 9: large(3) },
      { 9: large(-4) },
      { 9: undefined },
      { 9: large(2 ** 40) },
    ],
    ...[{ 7: large(good.length + 1) }, { 7: large(-1) }, { 7: large(0) }, { 7: undefined }],
    // Nothing says how it is packed, or it is of another kind than its column.
    ...[{ 4: undefined }, { 1: whole(FLOAT) }, { 1: undefined }],
  ]) {
    expect([place, await read({ place })]).toEqual([place, DAMAGED]);
  }
  // How much it is stands beside it only where that can be so.
  for (const [long, size] of [
    [good.length, `${good.length}B`],
    [2 ** 40, ''],
  ] as const) {
    const list = await leafOf(atOnePlace(good, 1, { place: { 7: large(long) } }), 'Columns');
    expect((await rowsOf(list))[0]).toEqual(['c0', 'int32', '', size]);
  }
  // In a group without rows nobody has to say anything.
  const place = { 1: whole(INT32), 4: whole(0), 7: large(good.length), 9: large(4) };
  const groups = [
    struct({ 1: list([struct({ 3: struct(place) })]), 3: large(2) }),
    struct({ 1: list([struct({ 2: large(0) })]), 3: large(0) }),
  ];
  const schema = list([
    struct({ 4: words('all'), 5: whole(1) }),
    leaf({ name: 'a', type: INT32 }, 0),
  ]);
  expect(await seen(footed(good, struct({ 2: schema, 4: list(groups) })[1]))).toEqual(['1', '2']);
});

test('a level that there cannot be is no missing value', async () => {
  const some = [int32(1), undefined, int32(3)];
  const file = (depth: number, levels: number) =>
    seen(
      parquetOf([{ name: 'a', type: INT32, values: some, depth }], {
        schema: Array.from({ length: levels }, (_, at) =>
          at === levels - 1
            ? leaf({ name: 'a', type: INT32 })
            : struct({ 3: whole(1), 4: words('in'), 5: whole(1) }),
        ),
        top: 1,
      }),
    );
  expect(await file(2, 2)).toEqual(['1', 'NULL', '3']);
  // Three, where there are two at most: as many bits, and one more than all of them.
  expect(await file(3, 2)).toBe('broken');
});

test('a schema that leaves something open, or says what nobody can, is refused', async () => {
  const read = (schema: Fields, type = INT32) => {
    const element = struct({ 1: whole(type), 3: whole(0), 4: words('a'), ...schema });
    return why(bookOf(parquetOf([], { schema: [element], top: 1 })));
  };
  expect(await read({})).toBe('it was read');
  expect(await read({ 2: whole(3) }, FIXED)).toBe('it was read');
  for (const [schema, type] of [
    // How often it is there; and how long one of a fixed length is.
    ...[[{ 3: undefined }, INT32] as const, [{ 3: whole(3) }, INT32] as const],
    ...[[{ 3: whole(-1) }, INT32] as const, [{ 5: whole(-1) }, INT32] as const],
    ...[[{}, FIXED] as const, [{ 2: whole(0) }, FIXED] as const],
    [{ 2: whole(-3) }, FIXED] as const,
  ]) {
    expect([schema, await read(schema, type)]).toEqual([schema, 'broken']);
  }
});

test('what a column is said to mean has to be something that its values can be', async () => {
  const unit = (nth: number) => ({ 1: flag(true), 2: struct({ [nth]: struct({}) }) });
  const bits = (many: number) => ({ 1: [3, Uint8Array.of(many)], 2: flag(false) }) as const;
  const day = double(1.5);
  for (const [type, as, value, shown, called] of [
    [DOUBLE, meant(6), day, number('1.5'), 'double'],
    [INT64, meant(6), int64(1n), number('1'), 'int64'],
    [INT64, meant(7, unit(1)), int64(1n), number('1'), 'int64'],
    [INT32, meant(7, unit(2)), int32(1), number('1'), 'int32'],
    [INT32, meant(8, unit(1)), int32(1), number('1'), 'int32'],
    [INT32, meant(10, bits(63)), int32(-1), number('-1'), 'int32'],
    [INT64, meant(10, bits(8)), int64(-1n), number('-1'), 'int64'],
    // Whether it has a sign is not said.
    [INT32, meant(10, { 1: [3, Uint8Array.of(32)] }), int32(-1), number('-1'), 'int32'],
    // Digits behind the point that are more than there are, fewer than none, or nowhere said.
    [INT32, meant(5, { 1: whole(5), 2: whole(3) }), int32(5), number('5'), 'int32'],
    [INT32, meant(5, { 1: whole(-2), 2: whole(3) }), int32(5), number('5'), 'int32'],
    [INT32, meant(5, { 2: whole(3) }), int32(5), number('5'), 'int32'],
    [INT64, meant(5, { 1: whole(150), 2: whole(200) }), int64(5n), number('5'), 'int64'],
    [BINARY, meant(14), text('HB'), { text: '2B: 48 42', is: 'bytes' }, 'binary'],
  ] as const) {
    const written = { type, as, values: [value] };
    expect([called, as, await column(written)]).toEqual([called, as, [shown]] as never);
    const columns = await leafOf(parquetOf([{ name: 'a', ...written }]), 'Columns');
    expect([as, (await rowsOf(columns))[0]?.[1]]).toEqual([as, called]);
  }
});

test('a value that is none of its kind is shown as what is there', async () => {
  const money = meant(5, { 1: whole(2), 2: whole(9) });
  // Nothing at all is no 0.00; and a day has no more than 24 hours.
  expect(await column({ type: BINARY, as: money, values: [new Uint8Array()] })).toEqual([
    { text: '0B:', is: 'bytes' },
  ]);
  const time = meant(7, { 1: flag(true), 2: struct({ 1: struct({}) }) });
  const shown = await column({
    type: INT32,
    as: time,
    values: [86_400_000, 86_400_001].map(int32),
  });
  expect(shown).toEqual([number('24:00:00'), number('86400001')]);
});

test('no number of the foot is rounded, and none is larger than its kind can be', async () => {
  const rows = (many: number) => why(bookOf(atOnePlace(good, 1, { rows: many })));
  expect(await rows(2 ** 40)).toBe('it was read');
  // -(2^52) - 1 is written as 2^53 + 1, which is 2^53 as soon as it is a number here: 2^52 rows.
  expect(await rows(-(2 ** 52) - 1)).toBe('broken');
  // Each of them can be said, and all of them together cannot.
  const many = atOnePlace(good, 1, { rows: 2 ** 51, groups: 5 });
  expect(await why(bookOf(many))).toBe('broken');
});

test('a name without its cells is no column, however many there are', async () => {
  const [most, more] = [16_384, 20];
  const names = Array.from({ length: most + more }, (_, at) =>
    leaf({ name: `c${at}`, type: INT32 }, 0),
  );
  const place = (from: number) =>
    struct({ 3: struct({ 1: whole(INT32), 4: whole(0), 7: large(good.length), 9: large(from) }) });
  /** One byte further it is something else. */
  const file = (bad: number) => {
    const all = struct({ 4: words('all'), 5: whole(names.length) });
    const chunks = names.map((_, at) => place(at === bad ? 5 : 4));
    const group = struct({ 1: list(chunks), 3: large(2) });
    const foot = struct({ 2: list([all, ...names]), 4: list([group]) });
    return footed(joined(good, new Uint8Array(1)), foot[1]);
  };
  // That there are more than are shown is said by their names.
  const full = await leafOf(file(-1), 'Rows');
  expect([full.columns.length, full.note]).toEqual([most + more, undefined]);
  const table = await leafOf(file(7), 'Rows');
  const [first = []] = await rowsOf(table, 0, 1);
  expect([table.columns.length, first.length]).toEqual([most - 1, most - 1]);
  expect(first.at(-1)).toBe('1');
  expect(table.note).toBe(
    'Not shown here: c7 (damaged); c16384, c16385, c16386, c16387, c16388, c16389, c16390, c16391, c16392, c16393, and 10 more (there are more columns than this can show).',
  );
});
