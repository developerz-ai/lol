import { expect, test } from '@ultimat3/testing';
import { zip as packed } from '../../../../../../packages/relay/dev/samples/make';
import { budget, docx } from '../../../../../../packages/relay/dev/samples/office';
import { toldIn } from './errors';
import type { Bytes } from './source';
import { xlsxBook } from './table/xlsx';
import { aStage } from './testing/file';
import { aPage } from './testing/page';
import { wordBy } from './word/word';
import { here, openZip, unpacked, zipOf } from './zip';

const bytes = (text: string): Bytes => new TextEncoder().encode(text);
const text = (of: Uint8Array) => new TextDecoder().decode(of);
const why = (promise: Promise<unknown>) =>
  promise.then(
    () => 'it worked',
    (error: unknown) => toldIn(error).reason,
  );

/** With this remark at its end, as its last record says. */
const remarked = (zip: Uint8Array, remark: Uint8Array): Bytes => {
  const all = new Uint8Array(Buffer.concat([zip, remark]));
  new DataView(all.buffer).setUint16(zip.length - 2, remark.length, true);
  return all;
};

test('what is in a zip is listed and unpacked, whatever its remark says', async () => {
  const files = { 'a.txt': 'one'.repeat(500), 'dir/größe.txt': 'two', empty: '' };
  // These read as the end of a zip with nothing in it, and as a zip.
  const empty = `PK\x05\x06${'\0'.repeat(18)}`;
  const remarks = ['', 'a remark at the end', `${empty} and more`, `at last ${empty}`].map(bytes);
  for (const remark of [...remarks, packed({ other: 'zip' })]) {
    const all = remarked(packed(files), remark);
    const { entries, more, isCut, unpack } = await openZip(here(all));
    expect(entries.map(({ name, size }) => [name, size])).toEqual([
      ['a.txt', 1500],
      ['dir/größe.txt', 3],
      ['empty', 0],
    ]);
    expect([more, isCut]).toEqual([false, false]);
    const [first, second, third] = entries;
    if (!first || !second || !third) expect.unreachable('three were packed');
    expect(first.packed).toBeLessThan(100);
    expect(text(await unpack(first, 1500))).toBe(files['a.txt']);
    expect(text(await unpack(second, 100))).toBe('two');
    expect(await unpack(third, 10)).toHaveLength(0);
  }
});

test('one that unpacks to more than is allowed is stopped, whatever it says of itself', async () => {
  const bomb = packed({ zeros: '\0'.repeat(3_000_000) });
  // It says that there is one byte in it.
  const at = bomb.length - 22 - 46 - 'zeros'.length;
  new DataView(bomb.buffer).setUint32(at + 24, 1, true);
  const { entries, unpack } = await openZip(here(bomb));
  const [entry] = entries;
  if (!entry) expect.unreachable('one was packed');
  expect(entry.size).toBe(1);
  expect(await why(unpack(entry, 1_000_000))).toBe('tooBig');
  expect(await why(unpack({ ...entry, packed: 2_000_000 }, 1_000_000))).toBe('tooBig');
  expect(await why(unpack({ ...entry, method: 99 }, 1e7))).toBe('broken');
  expect(await why(unpacked(bytes('no gzip'), 'gzip', 10))).toBe('broken');
});

test('what is no zip, or half of one, is broken', async () => {
  expect(await why(openZip(here(bytes('PK and nothing else'))))).toBe('broken');
  expect(await why(openZip(here(bytes(''))))).toBe('broken');
  expect(await why(openZip(here(packed({ a: 'b' }).slice(0, -30))))).toBe('broken');
  // Its list is there, and nothing in it is an entry: that is no empty zip.
  const lost = packed({ a: 'b' });
  lost.fill(0, lost.length - 22 - 46 - 1, lost.length - 22);
  expect(await why(openZip(here(lost)))).toBe('broken');
});

interface Listed {
  /** Each letter a byte. */
  readonly name: string;
  readonly flags?: number;
  readonly extra?: Uint8Array;
}
/** A list as a zip has it, with nothing before it: only the names are of interest. */
const listOf = (files: readonly Listed[]): Bytes =>
  new Uint8Array(
    Buffer.concat(
      files.flatMap(({ name, flags = 0, extra = new Uint8Array(0) }) => {
        const row = Buffer.alloc(46);
        row.writeUInt32LE(0x02014b50);
        row.writeUInt16LE(flags, 8);
        row.writeUInt16LE(name.length, 28);
        row.writeUInt16LE(extra.length, 30);
        return [row, Buffer.from(name, 'latin1'), extra];
      }),
    ),
  );
const ended = (list: Uint8Array): Bytes => {
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50);
  end.writeUInt32LE(list.length, 12);
  return new Uint8Array(Buffer.concat([list, end]));
};
const namesIn = async (...files: readonly Listed[]) =>
  (await openZip(here(ended(listOf(files))))).entries.map(({ name }) => name);
const inUtf8 = (name: string): string => Buffer.from(name).toString('latin1');

const UTF8 = 1 << 11;

test('a name is in UTF-8, or in the letters of a PC where it cannot be that', async () => {
  const pc = 'gr\x94\xe1e.txt';
  expect(
    await namesIn(
      { name: pc },
      { name: inUtf8('größe.txt') },
      { name: inUtf8('größe.txt'), flags: UTF8 },
      // It says that it is UTF-8, so it is a damaged one.
      { name: pc, flags: UTF8 },
      // One that was damaged before it was packed.
      { name: inUtf8('gr\ufffd.txt') },
    ),
  ).toEqual(['größe.txt', 'größe.txt', 'größe.txt', 'gr\ufffd\ufffde.txt', 'gr\ufffd.txt']);
  // Python has the same letters, where it is at hand.
  const high = Uint8Array.from({ length: 128 }, (_, at) => 128 + at);
  const [letters = ''] = await namesIn({ name: Buffer.from(high).toString('latin1') });
  expect([letters.length, letters.slice(0, 3), letters.slice(-3)]).toEqual([
    128,
    'Çüé',
    '²■\u00a0',
  ]);
  const python = Bun.which('python3');
  if (python === null) return;
  const code =
    'import sys; sys.stdout.buffer.write(bytes(range(128, 256)).decode("cp437").encode())';
  expect(letters).toBe(Bun.spawnSync([python, '-I', '-c', code]).stdout.toString());
});

test('a name that stands beside in Unicode is taken, when it is of this one', async () => {
  const beside = (of: string, name: string, version = 1): Uint8Array => {
    const field = Buffer.alloc(9);
    field.writeUInt16LE(0x7075);
    field.writeUInt16LE(5 + Buffer.byteLength(name), 2);
    field[4] = version;
    field.writeUInt32LE(Bun.hash.crc32(Buffer.from(of, 'latin1')), 5);
    // Other fields stand before and after it.
    const other = Buffer.from([0x55, 0x54, 3, 0, 1, 2, 3]);
    return Buffer.concat([other, field, Buffer.from(name), other]);
  };
  const name = '????.txt';
  const right = beside(name, 'заказ.txt');
  expect(
    await namesIn(
      { name, extra: right },
      { name: '\x94.txt', extra: beside('\x94.txt', 'ő.txt') },
      // Another program has changed the name, and left this.
      { name: 'new.txt', extra: right },
      { name, extra: beside(name, 'заказ.txt', 2) },
      { name, extra: beside(name, '') },
      { name: 'said.txt', flags: UTF8, extra: beside('said.txt', 'other.txt') },
      // It ends in the middle of the sum, and a field that says that it is longer than all of them.
      { name, extra: right.subarray(0, 14) },
      { name, extra: Buffer.from([1, 1, 0xff, 0xff, 0x75, 0x70]) },
    ),
  ).toEqual(['заказ.txt', 'ő.txt', 'new.txt', name, name, 'said.txt', name, name]);
});

test('one with a password says so of each file that has it', async () => {
  const list = listOf([{ name: 'a', flags: 1 }, { name: 'b' }, { name: 'c', flags: UTF8 | 9 }]);
  const { entries } = await openZip(here(ended(list)));
  expect(entries.map(({ isLocked }) => isLocked)).toEqual([true, false, true]);
});

test('a list that breaks off says so, and what is there before that is read', async () => {
  const [a, b, c] = ['a.txt', 'b.txt', 'c.txt'].map((name) => listOf([{ name }]));
  if (!a || !b || !c) expect.unreachable('three were made');
  const read = async (...parts: readonly Uint8Array[]) => {
    const { entries, more, isCut } = await openZip(here(ended(Buffer.concat(parts))));
    return [entries.map(({ name }) => name).join(' '), more, isCut];
  };
  expect(await read(a, b, c)).toEqual(['a.txt b.txt c.txt', false, false]);
  const damaged = b.slice();
  damaged.fill(0, 0, 4);
  expect(await read(a, damaged, c)).toEqual(['a.txt', false, true]);
  // One whose name goes on to where nothing is, and one that ends in its numbers or its sign.
  const long = c.slice();
  long[29] = 0xff;
  expect(await read(a, b, long)).toEqual(['a.txt b.txt', false, true]);
  expect(await read(a, b.subarray(0, 20))).toEqual(['a.txt', false, true]);
  expect(await read(a, b.subarray(0, 2))).toEqual(['a.txt', false, true]);
  // Its signature is no entry, and belongs to the list.
  expect(await read(a, b, Buffer.from('PK\x05\x05\x02\0ab'))).toEqual([
    'a.txt b.txt',
    false,
    false,
  ]);
});

test('of a list of more than 16 MB the first part is read, and that is not a damaged one', async () => {
  const row = listOf([{ name: 'x'.repeat(60_000) }]);
  const many = Buffer.concat(Array.from({ length: 300 }, () => row));
  const { entries, more, isCut } = await openZip(here(ended(many)));
  expect([entries.length, more, isCut]).toEqual([
    Math.floor((16 * 1024 * 1024) / row.length),
    true,
    false,
  ]);
  many.fill(0, 5 * row.length, 5 * row.length + 4);
  const damaged = await openZip(here(ended(many)));
  expect([damaged.entries.length, damaged.more, damaged.isCut]).toEqual([5, true, true]);
});

test('a file that is not what was packed is refused, by those who read tables and pages too', async () => {
  const files = { 'a.txt': 'balance: 1000\n'.repeat(9), 'b.txt': 'b' };
  const whole = zipOf(Object.entries(files).map(([name, content]) => [name, bytes(content)]));
  const one = whole.slice();
  one[one.indexOf(49)] = 57; // 1000 is 9000
  const { entries, unpack } = await openZip(here(one));
  const [first, second] = entries;
  if (!first || !second) expect.unreachable('two were packed');
  expect(await why(unpack(first, 1e6))).toBe('broken');
  expect(text(await unpack(second, 1e6))).toBe('b');
  // Packed, and longer than what a browser hands out at once.
  const long = await openZip(here(packed({ a: 'some words '.repeat(100_000) })));
  const [entry] = long.entries;
  if (!entry) expect.unreachable('one was packed');
  expect(await long.unpack(entry, 1e7)).toHaveLength(1_100_000);
  expect(await why(long.unpack({ ...entry, sum: entry.sum + 1 }, 1e7))).toBe('broken');

  /** Of the file in this place of its list the sum is another one. */
  const damaged = (file: Uint8Array, nth: number): Uint8Array => {
    const out = file.slice();
    const data = new DataView(out.buffer);
    let row = data.getUint32(out.length - 6, true);
    for (let at = 0; at < nth; at += 1) row += 46 + data.getUint16(row + 28, true);
    out[row + 16] = (out[row + 16] ?? 0) ^ 1;
    return out;
  };
  const book = async (file: Uint8Array) => {
    const { stage } = aStage('/a.xlsx', { '/a.xlsx': file });
    return xlsxBook(stage, await openZip(stage.source));
  };
  // The first one has the types of the others, and nobody reads that.
  expect((await book(damaged(budget(), 0))).length).toBeGreaterThan(0);
  expect(await why(book(damaged(budget(), 1)))).toBe('broken');
  using _ = aPage();
  /** Whether the library got it. */
  const isRead = async (file: Uint8Array): Promise<boolean> => {
    const { stage, hooks } = aStage('/a.docx', { '/a.docx': file });
    let isIt = false;
    const parseAsync = async () => {
      isIt = true;
    };
    await wordBy(async () => ({ parseAsync }) as never)(stage, hooks).catch(() => undefined);
    return isIt;
  };
  expect(await isRead(docx())).toBe(true);
  expect(await isRead(damaged(docx(), 1))).toBe(false);
});

test('what stands before a zip or after it is no part of it', async () => {
  const files = { 'a.txt': 'one', 'b/c.txt': 'two' };
  const zip = packed(files);
  const program = bytes(`#!/bin/sh\nunzip "$0"; exit\n${'x'.repeat(100_000)}`);
  const put = (...parts: readonly Uint8Array[]): Bytes => new Uint8Array(Buffer.concat(parts));
  const read = async (file: Bytes) => {
    const { entries, isCut, unpack } = await openZip(here(file));
    const all = await Promise.all(entries.map((entry) => unpack(entry, 100)));
    return [isCut, ...entries.map(({ name }, at) => [name, text(all[at] ?? new Uint8Array(0))])];
  };
  const whole = [false, ['a.txt', 'one'], ['b/c.txt', 'two']];
  expect(await read(put(program, zip))).toEqual(whole);
  expect(await read(put(zip, new Uint8Array(4000)))).toEqual(whole);
  expect(await read(put(program, zip, new Uint8Array(1)))).toEqual(whole);
  expect(await read(put(program, remarked(zip, bytes('a remark')), new Uint8Array(9)))).toEqual(
    whole,
  );
  // Of two the last one; and one in the remark of another is a remark, whatever stands before both.
  expect(await read(put(packed({ other: 'zip' }), zip))).toEqual(whole);
  expect(await read(remarked(zip, packed({ other: 'zip' })))).toEqual(whole);
  // And so it is with what stands before both, however many are in each other.
  const inner = remarked(packed({ inner: 'zip' }), packed({ most: 'zip' }));
  for (const before of [bytes(''), program, packed({ other: 'zip' })]) {
    expect(await read(put(before, remarked(zip, inner)))).toEqual(whole);
    expect(await read(put(before, remarked(zip, put(bytes('words'), inner))))).toEqual(whole);
    expect(await read(put(before, remarked(zip, inner), new Uint8Array(9)))).toEqual(whole);
  }
  // One with nothing in it, too: what stands in its remark is not in it.
  const none = packed({});
  for (const file of [none, remarked(none, inner)]) {
    expect(await read(file)).toEqual([false]);
    expect(await read(put(program, file))).toEqual([false]);
  }
  // A file in it, as it is, whose own last record says that its remark goes on to the end of all.
  const other = packed({ other: 'zip' });
  const holds = zipOf([
    ['other.zip', other],
    ...Object.entries(files).map(([name, content]) => [name, bytes(content)] as const),
  ]);
  const end = 30 + 'other.zip'.length + other.length;
  new DataView(holds.buffer).setUint16(end - 2, holds.length - end, true);
  for (const file of [holds, put(program, holds)]) {
    const { entries } = await openZip(here(file));
    expect(entries.map(({ name }) => name)).toEqual(['other.zip', ...Object.keys(files)]);
  }
  for (const file of [put(zip, bytes('junk')), put(zip, new Uint8Array(9), bytes('junk'))]) {
    expect(await why(openZip(here(file)))).toBe('broken');
  }
  // The last of three files: the names are here, and what they are of is not.
  const last = zip.slice();
  new DataView(last.buffer).setUint16(last.length - 22 + 4, 2, true);
  expect(await why(openZip(here(last)))).toBe('broken');
});

test('a large zip with a program before it is found too', async () => {
  const list = listOf([{ name: 'big.iso' }]);
  const record = Buffer.alloc(56);
  record.writeUInt32LE(0x06064b50);
  record.writeBigUInt64LE(BigInt(list.length), 40);
  record.writeBigUInt64LE(50n, 48);
  const place = Buffer.alloc(20);
  place.writeUInt32LE(0x07064b50);
  place.writeBigUInt64LE(BigInt(50 + list.length), 8);
  const end = Buffer.alloc(22, 0xff);
  end.writeUInt32LE(0x06054b50);
  end.writeUInt16LE(0, 20);
  const parts = [Buffer.alloc(50), list, record, place, end];
  for (const before of [0, 1000]) {
    const file = new Uint8Array(Buffer.concat([Buffer.alloc(before, 'x'), ...parts]));
    const read = async (all: Bytes) =>
      (await openZip(here(all))).entries.map(({ name, at }) => [name, at]);
    expect(await read(file)).toEqual([['big.iso', before]]);
    // In the remark of another it is a remark, and so is another in its own.
    const other = packed({ other: 'zip' });
    const program = Buffer.alloc(before, 'x');
    const holds = new Uint8Array(Buffer.concat([program, remarked(other, file)]));
    expect(await read(holds)).toEqual([['other', before]]);
    expect(await read(remarked(file, other))).toEqual([['big.iso', before]]);
    expect(await read(remarked(file, file))).toEqual([['big.iso', before]]);
  }
  record.fill(0, 0, 4);
  expect(await why(openZip(here(new Uint8Array(Buffer.concat(parts)))))).toBe('broken');
});

test('the zip handed to a library has the same files, not packed', async () => {
  const all = zipOf([
    ['word/document.xml', bytes('<w/>')],
    ['größe', bytes('')],
  ]);
  const { entries, unpack } = await openZip(here(all));
  expect(entries.map(({ name, method }) => [name, method])).toEqual([
    ['word/document.xml', 0],
    ['größe', 0],
  ]);
  const [entry] = entries;
  if (!entry) expect.unreachable('two were packed');
  expect(text(await unpack(entry, 100))).toBe('<w/>');
  // Another reader looks at the sum of each, in its head and in the list: 0x197ac316 for that text.
  const data = new DataView(all.buffer);
  const list = data.getUint32(all.length - 22 + 16, true);
  expect([data.getUint32(14, true), data.getUint32(list + 16, true)]).toEqual([
    Bun.hash.crc32('<w/>'),
    Bun.hash.crc32('<w/>'),
  ]);
});

// Where the list begins fits into 32 bits or not; how long it is does not. The last one has the longest
// remark there can be, and says before it where its numbers are.
for (const [listAt, remark] of [
  [11e9, 0],
  [3e9, 0],
  [11e9, 65_535],
] as const) {
  test(`in a large zip what does not fit stands elsewhere: ${listAt}, ${remark}`, async () => {
    // One entry of five gigabytes at the sixth one, and the list where no 32 bits reach.
    const name = bytes('big.iso');
    const list = new Uint8Array(46 + name.length + 28);
    const row = new DataView(list.buffer);
    row.setUint32(0, 0x02014b50, true);
    row.setUint16(10, 8, true);
    row.setUint32(16, 7, true);
    for (const field of [20, 24, 42]) row.setUint32(field, 0xffffffff, true);
    row.setUint16(28, name.length, true);
    row.setUint16(30, 28, true);
    list.set(name, 46);
    const extra = 46 + name.length;
    row.setUint16(extra, 1, true);
    row.setUint16(extra + 2, 24, true);
    for (const [nth, value] of [5e9, 4.9e9, 6e9].entries()) {
      row.setBigUint64(extra + 4 + nth * 8, BigInt(value), true);
    }
    const end64 = new Uint8Array(56);
    new DataView(end64.buffer).setUint32(0, 0x06064b50, true);
    new DataView(end64.buffer).setBigUint64(40, BigInt(list.length), true);
    new DataView(end64.buffer).setBigUint64(48, BigInt(listAt), true);
    const end = new Uint8Array(20 + 22);
    const last = new DataView(end.buffer);
    last.setUint32(0, 0x07064b50, true);
    last.setBigUint64(8, BigInt(listAt + list.length), true);
    last.setUint32(20, 0x06054b50, true);
    last.setUint32(32, 0xffffffff, true);
    last.setUint32(36, Math.min(listAt, 0xffffffff), true);
    last.setUint16(40, remark, true);
    const known = Buffer.concat([list, end64, end, new Uint8Array(remark)]);
    // Of the eleven gigabytes before it nothing but zeros is there.
    const { entries } = await openZip({
      size: async () => listAt + known.length,
      read: async (at, length) =>
        Uint8Array.from({ length }, (_, nth) => known[at + nth - listAt] ?? 0),
    });
    expect(entries).toEqual([
      { name: 'big.iso', size: 5e9, packed: 4.9e9, method: 8, isLocked: false, sum: 7, at: 6e9 },
    ]);
  });
}
