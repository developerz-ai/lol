// The heads of a tar, one after the other: those programs write, those they do not, and one that is cut.
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import {
  bytesOf,
  entries,
  headOf,
  joined,
  type Packed,
  record,
  tarOf,
} from '../../../../../test/archive-file';
import type { Bytes } from '../source';
import { here } from '../zip';
import { PackedTape, piecesOf } from './packed';
import { FileTape } from './tape';
import { BOUNDS, type Bounds, readTar } from './tar';

const listed = (file: Bytes, bounds?: Bounds) =>
  readTar(new FileTape(here(file), file.length), bounds);
const names = async (file: Bytes) => (await listed(file)).entries.map(({ name }) => name);
/** What stands where an entry says that its content is. */
const contentIn = (file: Bytes, one: { readonly at?: number; readonly size: number }) =>
  one.at === undefined
    ? undefined
    : new TextDecoder().decode(file.subarray(one.at, one.at + one.size));

test('one that is cut or damaged gives what stands before that, and says so', async () => {
  const [first, second] = [
    { name: 'a', content: 'one'.repeat(300) },
    { name: 'b', content: 'two' },
  ];
  const whole = tarOf([first, second]);
  // Head, two blocks, head, one block, and two empty ones.
  expect(whole).toHaveLength(7 * 512);
  for (const [length, found, end] of [
    [7 * 512, ['a', 'b'], 'all'],
    // Without its end, as some programs leave it.
    [5 * 512, ['a', 'b'], 'all'],
    [4 * 512, ['a', 'b'], 'cut'],
    [3 * 512 + 100, ['a'], 'cut'],
    [2 * 512, ['a'], 'cut'],
    [100, [], 'cut'],
  ] as const) {
    const list = await listed(whole.slice(0, length));
    expect([length, list.entries.map(({ name }) => name), list.end]).toEqual([
      length,
      [...found],
      end,
    ]);
  }
  const damaged = whole.slice();
  damaged[3 * 512 + 5] = 7;
  expect(await listed(damaged)).toMatchObject({ entries: [{ name: 'a' }], end: 'cut' });
  // Its sum is right, and its size is no number.
  for (const size of ['9'.repeat(11), '-1', new Uint8Array(12).fill(255)]) {
    expect(await listed(tarOf([first, { name: 'b', size }]))).toMatchObject({
      entries: [{ name: 'a' }],
      end: 'cut',
    });
  }
});

test('no size leads it back, or on for ever', async () => {
  const large = new Uint8Array(12);
  large[0] = 0x80;
  large[5] = 1; // 2 to the 48th
  const file = tarOf([{ name: 'large', size: large }, { name: 'never seen' }]);
  expect(await listed(file)).toEqual({
    entries: [{ name: 'large', is: 'file', size: 2 ** 48, at: 512 }],
    end: 'cut',
  });
  large.fill(0x7f, 1);
  expect(await listed(tarOf([{ name: 'larger', size: large }]))).toEqual({
    entries: [],
    end: 'cut',
  });
});

test('a list has an end: so many files, and so many letters in all of their names', async () => {
  const files = Array.from({ length: 50 }, (_, nth) => ({ name: `file-${nth + 10}` }));
  const few = await listed(tarOf(files), { ...BOUNDS, files: 20 });
  expect([few.entries.length, few.end]).toEqual([20, 'more']);
  const short = await listed(tarOf(files), { ...BOUNDS, letters: 70 });
  expect([short.entries.length, short.end]).toEqual([10, 'more']);
});

test('what follows a head is passed over by its kind, whatever it is called', async () => {
  const sparse = (goesOn: number) => (head: Bytes) => {
    head[482] = goesOn;
    head.set(bytesOf('00000100000\0'), 483);
  };
  const more = new Uint8Array(1024);
  more[504] = 1;
  const file = joined(
    entries([
      { name: 'dir/', type: '5', size: 700 },
      { name: 'old/', magic: '', type: '\0' },
      { name: 'old/file', magic: '', type: '\0', content: 'old' },
      { name: 'whole', type: '7', content: 'seven' },
      { name: 'hard', type: '1', to: 'old/file', size: 3 },
      { name: 'soft', type: '2', to: '../out' },
      { name: 'null', type: '3', size: 1 },
      { name: 'pipe', type: '6', size: 1 },
      { name: 'listed/', type: 'D', content: 'Yold\0' },
      { name: 'My disk', type: 'V' },
      { name: 'unknown', type: 'Q', content: 'is a file' },
      { name: 'one hole', type: 'S', content: 'x', more: sparse(0) },
    ]),
    // The holes of this one stand in two blocks after its head.
    headOf({ name: 'holes', type: 'S', size: 3, more: sparse(1) }),
    more,
    bytesOf('abc'),
    new Uint8Array(509),
    tarOf([{ name: 'last', content: 'end' }]),
  );
  const list = await listed(file);
  expect(list.end).toBe('all');
  expect(
    list.entries.map((one) => [one.name, one.is, one.size, one.to ?? contentIn(file, one)]),
  ).toEqual([
    ['dir/', 'folder', 0, undefined],
    ['old/', 'folder', 0, undefined],
    ['old/file', 'file', 3, 'old'],
    ['whole', 'file', 5, 'seven'],
    ['hard', 'link', 0, 'old/file'],
    ['soft', 'link', 0, '../out'],
    ['null', 'other', 0, undefined],
    ['pipe', 'other', 0, undefined],
    ['listed/', 'folder', 0, undefined],
    ['My disk', 'other', 0, undefined],
    ['unknown', 'file', 9, 'is a file'],
    ['one hole', 'other', 32768, undefined],
    ['holes', 'other', 32768, undefined],
    ['last', 'file', 3, 'end'],
  ]);
});

test('a file with holes is there when all is there that says where they are', async () => {
  const goesOn = (head: Bytes) => {
    head[482] = 1;
  };
  const more = new Uint8Array(512);
  more[504] = 1;
  const sparse = headOf({ name: 'holes', type: 'S', size: 0, more: goesOn });
  const start = joined(entries([{ name: 'a' }]), sparse);
  const seen = async (packed: Bytes, isPacked: boolean) => {
    const tape = isPacked
      ? new PackedTape(piecesOf(here(packed), 0, packed.length), {
          format: 'gzip',
          most: Infinity,
          signal: new AbortController().signal,
        })
      : new FileTape(here(packed), packed.length);
    const { entries: found, end } = await readTar(tape);
    return [found.map(({ name }) => name).join(' '), end];
  };
  for (const [rest, found, end] of [
    [new Uint8Array(0), 'a', 'cut'],
    [new Uint8Array(100), 'a', 'cut'],
    [more, 'a', 'cut'],
    [joined(more, new Uint8Array(511)), 'a', 'cut'],
    [joined(more, new Uint8Array(512)), 'a holes', 'all'],
  ] as const) {
    const file = joined(start, rest);
    expect([rest.length, await seen(file, false)]).toEqual([rest.length, [found, end]]);
    const packed = new Uint8Array(gzipSync(file));
    expect([rest.length, await seen(packed, true)]).toEqual([rest.length, [found, end]]);
  }
  // As far as this is read, and there would be more.
  const far = new FileTape(here(joined(start, more, more)), 1e9);
  far.take = async (length) => {
    if (far.at >= start.length) {
      far.end = 'more';
      return new Uint8Array(0);
    }
    far.at += length;
    return start.slice(far.at - length, far.at);
  };
  expect(await readTar(far)).toMatchObject({ entries: [{ name: 'a' }], end: 'more' });
});

test('a name that has no room in its head is found where it stands', async () => {
  const long = `${'dir/'.repeat(80)}größe.txt`;
  const pax = (...said: readonly string[]): Packed => ({
    name: 'pax',
    type: 'x',
    content: said.join(''),
  });
  const gnu = { name: '././@LongLink', magic: 'ustar  \0' };
  const file = tarOf([
    { name: 'b.txt', prefix: 'some/dir' },
    // GNU keeps times there.
    { name: 'c.txt', prefix: '01234567890', magic: 'ustar  \0' },
    { ...gnu, type: 'L', content: `${long}\0` },
    { name: long.slice(0, 100), content: 'gnu' },
    { ...gnu, type: 'K', content: `${long}\0` },
    { name: 'link', type: '2', to: long.slice(0, 100) },
    pax(record('mtime', '1.5'), record('path', long), record('size', '3')),
    { name: 'cut', size: 0, content: 'pax' },
    pax(record('linkpath', long)),
    { name: 'link', type: '2', to: 'cut' },
    { name: 'plain' },
    // For all that come, until it is taken back.
    { name: 'g', type: 'g', content: record('comment', '4d7a') + record('linkpath', 'all') },
    { name: 'global', type: '1', to: 'own' },
    { name: 'g', type: 'g', content: record('path', '') },
    pax(record('GNU.sparse.name', 'holes'), record('GNU.sparse.major', '1')),
    { name: 'GNUSparseFile.0/holes', content: '1\n0\n' },
  ]);
  expect(
    (await listed(file)).entries.map((one) => [one.name, one.to ?? contentIn(file, one)]),
  ).toEqual([
    ['some/dir/b.txt', ''],
    ['c.txt', ''],
    [long, 'gnu'],
    ['link', long],
    [long, 'pax'],
    ['link', long],
    ['plain', ''],
    ['global', 'all'],
    ['holes', undefined],
  ]);
});

test('however much is said of a file, its name is the one that is said there', async () => {
  const much = record('comment', 'c'.repeat(2 * 1024 * 1024));
  const file = tarOf([
    { name: 'p', type: 'x', content: much + record('path', 'the real one') },
    { name: 'short', content: 'a' },
    { name: 'next' },
  ]);
  expect(await names(file)).toEqual(['the real one', 'next']);
  // Longer than any name in a zip can be: its beginning, as nobody reads the rest.
  const long = { name: '././@LongLink', type: 'L', content: 'x'.repeat(3 * 1024 * 1024) };
  const [name] = await names(tarOf([long, { name: 'short' }]));
  expect(name).toBe('x'.repeat(65_535));
  // It is cut where a block ends, in the middle of that; and once more where it needs no more room.
  expect(await listed(file.subarray(0, 512 * 100))).toEqual({ entries: [], end: 'cut' });
  const full = record('comment', 'c'.repeat(1024 - ' comment=\n'.length - 4));
  expect(full).toHaveLength(1024);
  const two = tarOf([{ name: 'x', type: 'x', content: full }, { name: 'a' }]);
  expect(await listed(two.subarray(0, 1024))).toEqual({ entries: [], end: 'cut' });
});

test('what is said beside the files has an end too, all of it together', async () => {
  const said = { name: 'x', type: 'x', content: record('comment', 'c'.repeat(1000)) };
  const long = { name: '././@LongLink', type: 'L', content: 'n'.repeat(1000) };
  const file = tarOf([said, { name: 'a' }, long, { name: 'b' }, said, { name: 'c' }]);
  const read = async (most: number) => {
    const { entries: found, end } = await listed(file, { ...BOUNDS, said: most });
    return [found.length, end];
  };
  expect(await read(4000)).toEqual([3, 'all']);
  expect(await read(2500)).toEqual([2, 'more']);
  expect(await read(900)).toEqual([0, 'more']);
});

test('a few packed bytes that say much do not hold the page', async () => {
  const records = '6 a=b\n'.repeat(174_000);
  const file = tarOf([
    ...Array.from({ length: 60 }, () => ({ name: 'x', type: 'x', content: records })),
    { name: 'last' },
  ]);
  let last = performance.now();
  let longest = 0;
  const clock = setInterval(() => {
    longest = Math.max(longest, performance.now() - last);
    last = performance.now();
  }, 5);
  const began = performance.now();
  const { end } = await listed(file);
  await Bun.sleep(10);
  clearInterval(clock);
  expect(end).toBe('more');
  // Ten times of what it is on a machine that has nothing else to do.
  expect(longest).toBeLessThan(500);
  expect(performance.now() - began).toBeLessThan(10_000);
});

test('what is as good as what POSIX says is read as `tar` reads it', async () => {
  const x = (...said: readonly string[]): Packed => ({
    name: 'x',
    type: 'x',
    content: said.join(''),
  });
  const long = (content: string): Packed => ({ name: '././@LongLink', type: 'L', content });
  const last = { name: 'last', content: 'end' };
  const seen = async (...files: readonly Packed[]) => {
    const file = tarOf([...files, last]);
    const { entries: found, end } = await listed(file);
    return [end, ...found.map((one) => [one.name, one.size, one.to ?? contentIn(file, one)])];
  };
  // Of Solaris; and one that both have said, in either order.
  expect(
    await seen({ ...x(record('path', 'real')), type: 'X' }, { name: 'a', content: 'a' }),
  ).toEqual(['all', ['real', 1, 'a'], ['last', 3, 'end']]);
  for (const both of [
    [x(record('path', 'of x')), long('of L')],
    [long('of L'), x(record('path', 'of x'))],
  ]) {
    expect(await seen(...both, { name: 'a' })).toEqual([
      'all',
      ['of x', 0, ''],
      ['last', 3, 'end'],
    ]);
  }
  // A link that has the file with it.
  const link = { name: 'l', type: '1', to: 'a', size: 0, content: 'z'.repeat(600) };
  expect(await seen(x(record('size', '600')), link)).toEqual([
    'all',
    ['l', 600, 'a'],
    ['last', 3, 'end'],
  ]);
  // With holes: as large as it is with them.
  for (const key of ['GNU.sparse.realsize', 'GNU.sparse.size']) {
    const holes = x(record('GNU.sparse.major', '1'), record(key, '5000'));
    expect(await seen(holes, { name: 'h', content: 'x' })).toEqual([
      'all',
      ['h', 5000, undefined],
      ['last', 3, 'end'],
    ]);
  }
});

test('its sum is right too where a program took a byte for a number with a sign', async () => {
  const head = headOf({ name: 'über.txt' });
  const signed = head.reduce((sum, byte, at) => {
    if (at >= 148 && at < 156) return sum + 32;
    return sum + (byte > 127 ? byte - 256 : byte);
  }, 0);
  head.set(bytesOf(`${signed.toString(8).padStart(6, '0')}\0 `), 148);
  expect(await names(joined(head, tarOf([{ name: 'last' }])))).toEqual(['über.txt', 'last']);
  head.set(bytesOf(`${(signed + 1).toString(8).padStart(6, '0')}\0 `), 148);
  expect(await names(joined(head, tarOf([{ name: 'last' }])))).toEqual([]);
});

test('over the line come the heads, and not what is between them', async () => {
  const large = 5 * 1024 * 1024;
  const some = [1, 2, 3].map((nth) => ({ name: `large-${nth}`, content: new Uint8Array(large) }));
  const small = Array.from({ length: 3000 }, (_, nth) => ({ name: `small-${nth}`, content: 'x' }));
  const file = tarOf([...some, ...small]);
  const asked: number[] = [];
  const parts = here(file);
  const told: number[] = [];
  const tape = new FileTape(
    {
      size: parts.size,
      read: (at, length) => {
        asked.push(length);
        return parts.read(at, length);
      },
    },
    file.length,
    (at) => told.push(at),
  );
  const list = await readTar(tape);
  expect([list.entries.length, list.end]).toEqual([3003, 'all']);
  // Three megabytes of small ones are read as they are, in few parts.
  expect(asked.reduce((sum, length) => sum + length, 0)).toBeLessThan(5 * 1024 * 1024);
  expect(asked.length).toBeLessThan(20);
  expect(told).toEqual(told.toSorted((one, other) => one - other));
  expect(told.at(-1)).toBeGreaterThan(3 * large);
});

test('after so many ways to the server it stops, and says that there is more', async () => {
  // Of 2500 files of a megabyte only the heads are there.
  const [size, count] = [1024 * 1024, 2500];
  const step = size + 512;
  const head = headOf({ name: 'one', size });
  let ways = 0;
  const tape = new FileTape(
    {
      size: async () => step * count,
      read: async (at, length) => {
        ways += 1;
        const out = new Uint8Array(length);
        if (at % step === 0) out.set(head);
        return out;
      },
    },
    step * count,
  );
  const { entries: found, end } = await readTar(tape);
  expect([found.length, ways, end]).toEqual([2000, 2000, 'more']);
});

const tar = Bun.which('tar');
const isGnu =
  tar !== null && Bun.spawnSync([tar, '--version']).stdout.toString().includes('GNU tar');
for (const format of ['gnu', 'pax', 'ustar', 'v7', 'oldgnu']) {
  test(`what the tar of this machine packs as ${format} is listed as it lists it`, async () => {
    if (!isGnu || tar === null) return;
    const dir = mkdtempSync(join(tmpdir(), 'lol-tar-'));
    try {
      const run = (...args: readonly string[]): string => {
        const { stdout, stderr, exitCode } = Bun.spawnSync([tar, ...args], {
          cwd: dir,
          env: { ...process.env, LC_ALL: 'C.UTF-8' },
        });
        if (exitCode !== 0) expect.unreachable(stderr.toString());
        return stdout.toString();
      };
      const long = `${'folder-of-some-length/'.repeat(3)}a file of ${'x'.repeat(15)}.txt`;
      const longer = `${'folder-of-some-length/'.repeat(9)}größe-${'y'.repeat(70)}.txt`;
      const hasLong = format !== 'ustar' && format !== 'v7';
      const contents = { 'a.txt': 'hello', [long]: 'long', ...(hasLong && { [longer]: 'longer' }) };
      for (const [name, text] of Object.entries(contents))
        await Bun.write(join(dir, 'in', name), text);
      Bun.spawnSync(['ln', '-s', '../a.txt', join(dir, 'in/link')]);
      Bun.spawnSync(['ln', join(dir, 'in/a.txt'), join(dir, 'in/same')]);
      run(`--format=${format}`, '--sort=name', '-cf', 'out.tar', '-C', 'in', '.');
      const file = new Uint8Array(await Bun.file(join(dir, 'out.tar')).arrayBuffer());
      const list = await listed(file);
      const lines = run('--quoting-style=literal', '-tf', 'out.tar').trimEnd().split('\n');
      expect(list.entries.map(({ name }) => name)).toEqual(lines);
      expect(lines.length).toBeGreaterThan(5);
      expect(list.end).toBe('all');
      for (const [name, text] of Object.entries(contents)) {
        const one = list.entries.find((entry) => entry.name === `./${name}`);
        expect([name, one && contentIn(file, one)]).toEqual([name, text]);
      }
      expect(list.entries.filter(({ is }) => is === 'link').map(({ to }) => to)).toEqual([
        '../a.txt',
        './a.txt',
      ]);
    } finally {
      rmSync(dir, { recursive: true });
    }
  });
}
