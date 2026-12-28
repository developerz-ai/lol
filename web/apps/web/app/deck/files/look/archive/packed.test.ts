// What comes out of a packed file, as it is asked for: cut, damaged, far more than it says, or closed
// while it is read.
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import { asBrowser, bytesOf, entries, joined } from '../../../../../test/archive-file';
import { because, toldIn } from '../errors';
import type { Bytes } from '../source';
import { here, type Parts } from '../zip';
import { kept, PackedTape, piecesOf, type Unpacking } from './packed';
import { firstOf } from './tape';
import { readTar } from './tar';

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
  // Whoever asks once more hears the same.
  expect(await tape.take(1)).toHaveLength(0);
  expect(tape.end).toBe('cut');
});

test('a tar in a gzip that ends before its last file does is cut', async () => {
  const [first, second] = [{ name: 'a' }, { name: 'b', content: 'x'.repeat(3000) }];
  const tar = entries([first, second]);
  const zeros = new Uint8Array(100);
  // Its content is missing, or only a part of it is there, or nothing but what fills up its last block.
  for (const [length, end] of [
    [1024, 'cut'],
    [2000, 'cut'],
    [1024 + 3000, 'cut'],
    [tar.length, 'all'],
  ] as const) {
    const packed = gzipSync(tar.subarray(0, length));
    const { entries: found, end: seen } = await readTar(tapeOf(packed));
    expect([length, found.map(({ name }) => name), seen]).toEqual([length, ['a', 'b'], end]);
    // The browser fails at zeros behind it, each time it is asked.
    using _ = asBrowser(packed);
    expect([length, (await readTar(tapeOf(joined(packed, zeros)))).end]).toEqual([length, end]);
  }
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

const members = ['one\n', lines(3000), '', 'two\n', lines(500)].map((each) => gzipSync(each));
const inAll = `one\n${lines(3000)}two\n${lines(500)}`;

test('a gzip that is several, one behind the other, is all of them', async () => {
  using browser = asBrowser(...members);
  const got = await firstOf(tapeOf(joined(...members)), 1e9);
  expect([text(got.bytes) === inAll, got.end]).toEqual([true, 'all']);
  expect(browser.began).toBe(members.length);
  // However they lie in the pieces that come over the line.
  for (const at of [1, 5, 9, 10, 11, 100]) {
    const [first = new Uint8Array(0), second = new Uint8Array(0)] = members;
    const all = joined(first, second);
    const pieces = piecesOf(here(all), 0, first.length + at);
    const rest = piecesOf(here(all), first.length + at, all.length);
    const parted = (async function* () {
      yield* pieces;
      yield* rest;
    })();
    const tape = new PackedTape(parted, { format: 'gzip', most: Infinity, signal: never });
    expect([at, (await tape.take(1e9)).length, tape.end]).toEqual([
      at,
      4 + lines(3000).length,
      'all',
    ]);
  }
});

test('zeros behind it are no damage, and anything else is', async () => {
  const [one = new Uint8Array(0), , none = new Uint8Array(0)] = members;
  for (const member of [one, none]) {
    using _ = asBrowser(member);
    const whole = member === one ? 'one\n' : '';
    for (const [more, end] of [
      [new Uint8Array(1), 'all'],
      [new Uint8Array(100_000), 'all'],
      [bytesOf('junk'), 'cut'],
      [joined(new Uint8Array(100_000), bytesOf('junk')), 'cut'],
    ] as const) {
      const got = await firstOf(tapeOf(joined(member, more)), 1e9);
      expect([more.length, got.end]).toEqual([more.length, end]);
      // Behind other things the last part is lost, as a browser gives nothing of it.
      if (end === 'all') expect(text(got.bytes)).toBe(whole);
    }
  }
});

test('a head that stands in what is packed begins nothing', async () => {
  // Not made smaller, so it is in there as it is: each `.gz` in a `.tar.gz` is.
  const inner = joined(...members, new Uint8Array(20));
  const outer = gzipSync(inner, { level: 0 });
  const got = await firstOf(tapeOf(outer), 1e9);
  expect([Buffer.from(got.bytes).equals(inner), got.end]).toEqual([true, 'all']);
  // Damaged right behind that head: it is cut, and what stands in it is not shown as if it came next.
  using browser = asBrowser(outer.subarray(0, outer.indexOf(members[1] ?? '') + 1));
  const cut = await firstOf(tapeOf(outer), 1e9);
  expect([cut.end, browser.began]).toEqual(['cut', 1]);
});

test('a gzip of a million parts with nothing in them has an end', async () => {
  const none = gzipSync('');
  using browser = asBrowser(none);
  const many = joined(...Array.from({ length: 21_000 }, () => none));
  const tape = tapeOf(many);
  expect([await tape.take(1), tape.end]).toEqual([new Uint8Array(0), 'more']);
  expect(browser.began).toBe(20_000);
});

test('a damaged one behind one with nothing in it is begun once, and it is cut', async () => {
  const [log, none] = [gzipSync('a log\n'), gzipSync('')];
  // As `bgzip` ends each of its files, two of them joined.
  using browser = asBrowser(log, none);
  const damaged = gzipSync('another\n');
  damaged[10] = 0xff;
  for (const [before, words, began] of [
    [[log, none], 'a log\n', 3],
    [[log, none, none], 'a log\n', 4],
    [[none], '', 2],
    [[log], 'a log\n', 2],
  ] as const) {
    browser.began = 0;
    const got = await firstOf(tapeOf(joined(...before, damaged)), 1e6);
    expect([text(got.bytes), got.end, browser.began]).toEqual([words, 'cut', began]);
  }
});

test('a file that ends sooner than it says ends the pieces too', async () => {
  const pieces = piecesOf({ size: async () => 100, read: async () => new Uint8Array(0) }, 0, 100);
  expect((await pieces.next()).done).toBe(true);
});
