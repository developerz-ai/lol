// What is not read of a Parquet file, and what of a large or a broken one is.
import { expect, test } from '@ultimat3/testing';
import {
  BINARY,
  branch,
  DOUBLE,
  double,
  INT32,
  int32,
  leaf,
  parquetOf,
  struct,
} from '../../../../../../../../packages/relay/dev/samples/parquet';
import {
  bookOf,
  column,
  leafOf,
  number,
  one,
  rowsOf,
  stageOf,
  why,
} from '../../../../../../test/parquet-file';
import { because, toldIn } from '../../errors';
import type { Table } from '../../grid/book';
import { parquetBook } from '../parquet';

const MB = 1024 * 1024;
const text = (letters: string) => new TextEncoder().encode(letters);

/** As in a browser that has no more than gzip. */
const withoutOthers = async (look: () => Promise<void>): Promise<void> => {
  const { DecompressionStream: all } = globalThis;
  globalThis.DecompressionStream = class extends all {
    constructor(format: Bun.CompressionFormat) {
      if (format !== 'gzip') throw new TypeError(format);
      super(format);
    }
  };
  try {
    await look();
  } finally {
    globalThis.DecompressionStream = all;
  }
};

test('a column that is not read is named with its reason, and the others stay', async () => {
  const some = [one('a'), one('b', { codec: 5 }), one('c', { codec: 7 }), one('d', { codec: 99 })];
  const strange = [
    one('e', { other: [5, Uint8Array.of(1)] }),
    one('f', { other: [77, Uint8Array.of(1)] }),
  ];
  const old = one('y', { said: { levelsBy: 4 } });
  const damaged = [
    one('g', { other: [0, new Uint8Array(3)] }),
    one('h', { other: [8, Uint8Array.of(1)] }),
  ];
  await withoutOthers(async () => {
    const file = parquetOf([...some, one('z', { codec: 6 }), old, ...strange, ...damaged]);
    const table = await leafOf(file, 'Rows');
    expect([table.columns, await rowsOf(table)]).toEqual([['a'], [['1']]]);
    expect(table.note).toBe(
      'Not shown here: b and c (packed with LZ4, which this browser cannot unpack); d (packed with #99, which this browser cannot unpack); z (packed with zstd, which this browser cannot unpack); y (written as BIT_PACKED, which is not read here); e (written as DELTA_BINARY_PACKED, which is not read here); f (written as #77, which is not read here); g and h (damaged).',
    );
    const many = Array.from({ length: 25 }, (_, at) => one(`no. ${at}`, { codec: 6 }));
    // Of none of them there are rows, and so there are only the columns, with how many rows there would be.
    const [only, ...others] = await bookOf(parquetOf(many));
    expect([only?.name, others.length]).toEqual(['Columns', 0]);
    expect((await only?.open())?.note).toBe(
      'The file has 1 row. Not shown here: no. 0, no. 1, no. 2, no. 3, no. 4, no. 5, no. 6, no. 7, no. 8, no. 9, and 15 more (packed with zstd, which this browser cannot unpack).',
    );
  });
  // Where the browser has it, it is read.
  const read = await leafOf(parquetOf([one('z', { codec: 6 })]), 'Rows');
  expect([await rowsOf(read), read.note]).toEqual([[['1']], undefined]);
});

test(
  'of a large file only its end and the first pages of each column come over the line',
  async () => {
    const rows = 300_000;
    const values = Array.from({ length: rows }, (_, at) => double(Math.sin(at)));
    const wide = Array.from({ length: 8 }, (_, at) => ({
      name: `c${at}`,
      type: DOUBLE,
      values,
      per: 5000,
    }));
    const file = parquetOf(wide);
    expect(file.length).toBeGreaterThan(18 * MB);
    const { stage, asked } = stageOf(file);
    const [leaf] = await parquetBook(stage);
    const came = () => asked.reduce((sum, { length }) => sum + length, 0);
    expect(came()).toBeLessThan(128 * 1024);
    const table = (await leaf?.open()) as Table;
    expect([table.size, table.more, table.note]).toEqual([
      ...[10_000, true, 'The file has 300,000 rows. These are the first 10,000 of them.'],
    ]);
    expect((await rowsOf(table, 9_999))[0]?.[7]).toBe(String(Math.sin(9_999)));
    const all = came();
    expect(all).toBeLessThan(3 * MB);
    // Opened again nothing of it comes a second time.
    expect(await leaf?.open()).toBe(table);
    expect(came()).toBe(all);

    // Groups that are small are shown whole, as many of them as are not too much together.
    const some = parquetOf(
      wide.slice(0, 1).map((one) => ({ ...one, values: values.slice(0, 40_000) })),
      { per: 15_000 },
    );
    expect(await leafOf(some, 'Rows')).toMatchObject({ size: 40_000, more: false });
    const parts = await leafOf(parquetOf(wide, { per: 100_000 }), 'Rows');
    expect([parts.size, parts.more]).toEqual([200_000, true]);
  },
  { timeoutMs: 60_000 },
);

test('a foot that is longer than what came first is read whole, and a page with a long head too', async () => {
  const many = Array.from({ length: 1500 }, (_, at) => ({
    name: `column ${at} ${'x'.repeat(40)}`,
    type: INT32,
    values: [int32(at)],
  }));
  const table = await leafOf(parquetOf(many), 'Rows');
  expect([table.columns.length, (await rowsOf(table))[0]?.[1499]]).toEqual([1500, '1499']);
  // Its least and its largest value stand there as well.
  expect(await column({ type: INT32, values: [int32(5)], least: 'y'.repeat(100_000) })).toEqual([
    number('5'),
  ]);
});

test('what is no whole file is refused, and one with a password is said to be one', async () => {
  const good = parquetOf([{ name: 'a', type: INT32, values: [int32(1)] }]);
  expect(await why(bookOf(good))).toBe('it was read');
  for (let end = 0; end < good.length; end += 7) {
    expect([end, await why(bookOf(good.subarray(0, end)))]).toEqual([end, 'broken']);
  }
  const ending = (foot: number, sign = 'PAR1') => {
    const file = new Uint8Array(good);
    new DataView(file.buffer).setUint32(file.length - 8, foot, true);
    file.set(text(sign), file.length - 4);
    return why(bookOf(file));
  };
  expect(await ending(good.length)).toBe('broken');
  expect(await ending(0xffffffff)).toBe('tooLong');
  expect(await ending(3)).toBe('broken');
  expect(await ending(10, 'PARE')).toBe('locked');
  // A schema that says more than there is, or less, or goes down for ever.
  const one = leaf({ name: 'a', type: INT32 });
  for (const [top, schema] of [
    ...[
      [2, [one]],
      [1, [one, one]],
      [1, []],
      [-1, [one]],
      [1, [leaf({ name: 'a', type: 99 })]],
    ],
    [1, Array.from({ length: 5000 }, () => branch('in', 1))],
  ] as const) {
    expect(await why(bookOf(parquetOf([], { schema, top })))).toBe('broken');
  }
});

test('what is damaged is told of its column, also when it is all of them', async () => {
  // Each byte of the pages in turn is another one: a number may be another one, and no more than that.
  const values = [1, 2, 3].map(int32);
  const file = parquetOf([
    { name: 'a', type: INT32, values, codec: 1, isByWords: true },
    { name: 'b', type: INT32, values: [...values.slice(1), undefined], codec: 2 },
  ]);
  const last = file.length - 8 - new DataView(file.buffer).getUint32(file.length - 8, true);
  for (let at = 4; at < last; at += 1) {
    const other = new Uint8Array(file);
    other[at] = (other[at] ?? 0) ^ 0xff;
    const [leaf] = await bookOf(other);
    const table = await leaf?.open().catch((error: unknown) => toldIn(error).reason);
    if (typeof table === 'string') expect([at, table]).toEqual([at, 'broken']);
    else expect([at, (await table?.rows(0, 3))?.length]).toEqual([at, 3]);
  }
  // The foot can say less than the schema: what is there is shown.
  const less = { schema: ['a', 'b'].map((name) => leaf({ name, type: INT32 })), top: 2 };
  const table = await leafOf(parquetOf([one('a')], less), 'Rows');
  expect([table.columns, table.note]).toEqual([['a'], 'Not shown here: b (damaged).']);
  // A page that says another length than it has.
  for (const [codec, said] of [
    ...[
      [0, { packed: 3 }],
      [1, { packed: 3 }],
      [1, { packed: 90 }],
      [1, { size: 200 }],
    ],
    ...[
      [1, { size: 3 }],
      [2, { packed: 3 }],
      [2, { size: 200 }],
      [2, { size: 3 }],
    ],
  ] as const) {
    const wrong = why(leafOf(parquetOf([one('a', { values, codec, said })]), 'Rows'));
    expect([codec, said, await wrong]).toEqual([codec, said, 'broken']);
  }
  // A text that says it is longer than what is left.
  const long = one('a', { type: BINARY, other: [0, Uint8Array.of(9, 0, 0, 0, 65)] });
  expect(await why(leafOf(parquetOf([long]), 'Rows'))).toBe('broken');
  const short = parquetOf([{ name: 'a', type: INT32, values, other: [0, new Uint8Array(4)] }]);
  expect(await why(leafOf(short, 'Rows'))).toBe('broken');
});

test(
  'what would take too much is left out, and so is a column that is locked',
  async () => {
    // As much as there may be, by itself or with the others: it is not even unpacked.
    const five = Array.from({ length: 5 }, (_, at) =>
      one(`large ${at}`, { codec: 2, said: { size: 60 * MB } }),
    );
    const file = parquetOf([
      ...[one('a'), one('huge', { codec: 1, said: { size: 65 * MB } }), ...five],
      one('b', { foot: { 8: struct({ 1: struct({}) }) } }),
    ]);
    const table = await leafOf(file, 'Rows');
    expect([table.columns, table.note]).toEqual([
      ['a'],
      'Not shown here: b (encrypted); huge and large 4 (too large); large 0, large 1, large 2, and large 3 (damaged).',
    ]);
    // Over the line there is not more of it either.
    const long = Array.from({ length: 5 }, (_, at) =>
      one(`c${at}`, { other: [0, new Uint8Array(11 * MB)] }),
    );
    const { stage, asked } = stageOf(parquetOf(long));
    const [leaf] = await parquetBook(stage);
    expect(await leaf?.open()).toMatchObject({
      columns: ['c0', 'c1', 'c2', 'c3'],
      note: 'Not shown here: c4 (too large).',
    });
    expect(asked.reduce((sum, { length }) => sum + length, 0)).toBeLessThan(49 * MB);
  },
  { timeoutMs: 60_000 },
);

test('that the file is another one, or its window is closed, is no damage', async () => {
  const values = Array.from({ length: 300_000 }, () => int32(1));
  const file = parquetOf(['a', 'b'].map((name) => one(name, { values, per: 300_000 })));
  const { stage, close } = stageOf(file);
  const [rows] = await parquetBook(stage);
  let isGone = true;
  const read = stage.source.read.bind(stage.source);
  // The first column is there by then.
  Object.assign(stage.source, {
    read: (at: number, length: number) =>
      isGone && at > MB ? Promise.reject(because('changed')) : read(at, length),
  });
  expect(await why(rows?.open() ?? Promise.resolve())).toBe('changed');
  // When it can be read again it is.
  isGone = false;
  expect((await rows?.open())?.size).toBe(300_000);
  const other = stageOf(file);
  const [again] = await parquetBook(other.stage);
  const opened = again?.open();
  other.close();
  await expect(opened).rejects.toThrow('abort');
  close();
});
