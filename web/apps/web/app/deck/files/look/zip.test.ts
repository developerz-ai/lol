import { expect, test } from '@ultimat3/testing';
import { zip as packed } from '../../../../../../packages/relay/dev/samples/make';
import { toldIn } from './errors';
import type { Bytes } from './source';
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
    const { entries, more, unpack } = await openZip(here(all));
    expect(entries.map(({ name, size }) => [name, size])).toEqual([
      ['a.txt', 1500],
      ['dir/größe.txt', 3],
      ['empty', 0],
    ]);
    expect(more).toBe(false);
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
    expect(entries).toEqual([{ name: 'big.iso', size: 5e9, packed: 4.9e9, method: 8, at: 6e9 }]);
  });
}
