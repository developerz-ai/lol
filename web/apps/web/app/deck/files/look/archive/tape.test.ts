// What comes out of a packed file, as it is asked for: cut, damaged, far more than it says, or closed
// while it is read.
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import { bytesOf } from '../../../../../test/archive-file';
import { because, toldIn } from '../errors';
import type { Bytes } from '../source';
import { here, type Parts } from '../zip';
import { firstOf, kept, PackedTape, piecesOf, type Unpacking } from './tape';

const never = new AbortController().signal;
const tapeOf = (packed: Uint8Array, how: Partial<Unpacking> = {}) =>
  new PackedTape(piecesOf(here(new Uint8Array(packed)), 0, packed.length), {
    format: 'gzip',
    most: Infinity,
    signal: never,
    ...how,
  });
const text = (bytes: Uint8Array) => new TextDecoder().decode(bytes);
/** So that it does not become small. */
const lines = (many: number): string =>
  Array.from({ length: many }, (_, at) => `${at} ${Math.sin(at)}\n`).join('');

test('it is taken and passed over, piece by piece, to its end', async () => {
  const all = lines(20_000);
  const tape = tapeOf(gzipSync(all));
  expect(text(await tape.take(10))).toBe(all.slice(0, 10));
  await tape.skip(200_000);
  expect(tape.at).toBe(200_010);
  expect(text(await tape.take(100_000))).toBe(all.slice(200_010, 300_010));
  const rest = await tape.take(1e9);
  expect([text(rest) === all.slice(300_010), tape.at, tape.end]).toEqual([true, all.length, 'all']);
  expect(await tape.take(1)).toHaveLength(0);
  await tape.skip(1);
  expect(tape.end).toBe('cut');
});

test('of one that is cut or damaged there is what came before that', async () => {
  const all = lines(20_000);
  const packed = gzipSync(all);
  const half = await firstOf(tapeOf(packed.subarray(0, packed.length / 2)), 1e9);
  expect(half.end).toBe('cut');
  expect(half.bytes.length).toBeGreaterThan(all.length / 3);
  expect(all.startsWith(text(half.bytes))).toBe(true);
  const short = await firstOf(tapeOf(gzipSync('a few words').subarray(0, -9)), 100);
  expect([text(short.bytes), short.end]).toEqual(['a few words', 'cut']);
  const none = await firstOf(tapeOf(bytesOf('\x1f\x8b and no gzip')), 100);
  expect([none.bytes.length, none.end]).toEqual([0, 'cut']);
});

test('it is counted as it comes: a few bytes that are gigabytes end where they are told to', async () => {
  // It says of itself that it is four bytes.
  const bomb = gzipSync(new Uint8Array(100 * 1024 * 1024));
  new DataView(bomb.buffer, bomb.byteOffset).setUint32(bomb.length - 4, 4, true);
  const tape = tapeOf(bomb, { most: 20 * 1024 * 1024 });
  await tape.skip(1e12);
  expect(tape.end).toBe('more');
  expect(tape.at).toBeLessThan(24 * 1024 * 1024);
  const first = await firstOf(tapeOf(bomb), 1000);
  expect([first.bytes.length, first.end]).toEqual([1000, 'more']);
  const exact = await firstOf(tapeOf(gzipSync('x'.repeat(1000))), 1000);
  expect([exact.bytes.length, exact.end]).toEqual([1000, 'all']);
});

test('and so is what is read for it, also where nothing comes of it', async () => {
  // Blocks with nothing in them: a deflate stream can have any number of those.
  const packed = new Uint8Array(5 * 600_000);
  for (let at = 0; at < packed.length; at += 5) packed.set([0, 0, 0, 0xff, 0xff], at);
  const told: number[] = [];
  const tape = tapeOf(packed, {
    format: 'deflate-raw',
    mostPacked: 1024 * 1024,
    onPacked: (bytes) => told.push(bytes),
  });
  expect(await tape.take(1)).toHaveLength(0);
  expect(tape.end).toBe('more');
  expect(told.slice(0, 3)).toEqual([32 * 1024, 96 * 1024, 224 * 1024]);
  expect(told.at(-1)).toBeLessThan(2.1 * 1024 * 1024);
  // As long as it is allowed to be, and at its end.
  const small = gzipSync('all of it');
  const whole = tapeOf(small, { mostPacked: small.length });
  expect([text(await whole.take(100)), whole.end]).toEqual(['all of it', 'all']);
});

test('a file that cannot be read is no file that is cut', async () => {
  const packed = gzipSync(lines(20_000));
  const parts: Parts = {
    size: async () => packed.length,
    read: async (at, length) => {
      if (at > 0) throw because('changed');
      return new Uint8Array(packed.subarray(at, at + length));
    },
  };
  const tape = new PackedTape(piecesOf(parts, 0, packed.length), {
    format: 'gzip',
    most: Infinity,
    signal: never,
  });
  const error = await tape.take(1e9).catch((thrown: unknown) => thrown);
  expect(toldIn(error).reason).toBe('changed');
});

test('what was closed asks for nothing more', async () => {
  const packed = gzipSync(lines(200_000));
  let asked = 0;
  const closing = new AbortController();
  const parts: Parts = {
    size: async () => packed.length,
    read: async (at, length) => {
      asked += 1;
      return new Uint8Array(packed.subarray(at, at + length));
    },
  };
  const tape = new PackedTape(piecesOf(parts, 0, packed.length), {
    format: 'gzip',
    most: Infinity,
    signal: closing.signal,
  });
  await tape.take(10);
  closing.abort();
  const error = await tape.take(1e9).catch((thrown: unknown) => thrown);
  expect(error).toBe(closing.signal.reason);
  tape.close();
  await Bun.sleep(5);
  // One more may be on its way by then, of seven.
  expect(asked).toBeLessThan(3);
  expect(packed.length).toBeGreaterThan(1.9 * 1024 * 1024);
});

test('what came once is there for all who go through it, at the same time too', async () => {
  let asked = 0;
  const all = new Uint8Array(200_000).map((_, at) => at % 251);
  const parts: Parts = {
    size: async () => all.length,
    read: async (at, length) => {
      asked += 1;
      return all.slice(at, at + length);
    },
  };
  const pieces = kept(piecesOf(parts, 0, all.length));
  const through = async (): Promise<Bytes> => {
    const got: Bytes[] = [];
    const each = pieces();
    for (let one = await each.next(); one.done !== true; one = await each.next())
      got.push(one.value);
    return new Uint8Array(Buffer.concat(got));
  };
  for (const got of await Promise.all([through(), through(), through()])) expect(got).toEqual(all);
  expect(await through()).toEqual(all);
  expect(asked).toBe(3);
});

test('a file that ends sooner than it says ends the pieces too', async () => {
  const pieces = piecesOf({ size: async () => 100, read: async () => new Uint8Array(0) }, 0, 100);
  expect((await pieces.next()).done).toBe(true);
});
