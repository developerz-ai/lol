import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { readdir, stat } from 'node:fs/promises';
import { join } from 'node:path';
import { EMPTY_STAMP, MAX_FILE_BYTES, MAX_LOOK_BYTES } from '@web/protocol';
import { problemIn } from '../problem';
import script from './scripts/files.sh' with { type: 'text' };
import { code, REPO, startFiles as start, startScript } from './testing/files';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

test('a save is refused when somebody else has written the file meanwhile, an agent for one', async () => {
  await using at = await start(REPO);
  const path = `${at.home}/shop/src/a.ts`;
  const { text, stamp } = await at.files.read(path);
  expect(text).toBe('one\n');
  await at.sshd.shell("printf 'by the agent\\n' >shop/src/a.ts");
  expect(await code(at.files.write(path, 'mine\n', stamp))).toBe('changed');
  expect((await at.files.read(path)).text).toBe('by the agent\n');
  // Nothing of the try is left beside it.
  expect(await at.sshd.shell('ls -A shop/src')).toBe('a.ts\n');
});

test('saved, it keeps its rights, a link stays one, and the next save needs no new look', async () => {
  await using at = await start(`${REPO}
    printf '#!/bin/sh\\n' >run.sh && chmod 750 run.sh && ln -s run.sh link.sh`);
  const path = `${at.home}/shop/link.sh`;
  const first = await at.files.read(path);
  const second = await at.files.write(path, '#!/bin/sh\r\necho ü 🚀\n', first.stamp);
  // It says which file that was.
  expect(second.path).toBe(`${at.home}/shop/run.sh`);
  await at.files.write(path, 'echo "$HOME" `id`\n', second.stamp);
  expect(
    await at.sshd.shell('cat shop/run.sh; stat -c %a shop/run.sh; readlink shop/link.sh'),
  ).toBe('echo "$HOME" `id`\n750\nrun.sh\n');
  expect((await at.files.read(path)).stamp).not.toBe(second.stamp);
});

test('what is no text, too large, not there or not allowed is said, and nothing is guessed', async () => {
  await using at = await start(`${REPO}
    printf 'a\\0b' >nul && printf '\\377\\376x' >bytes && printf '\\357\\273\\277bom\\r\\n' >bom
    head -c ${MAX_FILE_BYTES + 1} /dev/zero | tr '\\0' a >large
    printf secret >locked && chmod 0 locked`);
  const dir = `${at.home}/shop`;
  const read = (name: string) => code(at.files.read(`${dir}/${name}`));
  expect([await read('nul'), await read('bytes')]).toEqual(['not_text', 'not_text']);
  expect([await read('large'), await read('gone'), await read('src')]).toEqual([
    'too_big',
    'not_found',
    'not_found',
  ]);
  if (process.getuid?.() !== 0) expect(await read('locked')).toBe('not_allowed');
  expect((await at.files.read(`${dir}/bom`)).text).toBe('\ufeffbom\r\n');
  for (const bad of ['relative', '', '/a\0b'])
    expect(await code(at.files.read(bad))).toBe('invalid');
  const { stamp } = await at.files.read(`${dir}/b.md`);
  expect(await code(at.files.write(`${dir}/b.md`, 'a\0b', stamp))).toBe('not_text');
  const large = 'ü'.repeat(MAX_FILE_BYTES / 2 + 1);
  expect(await code(at.files.write(`${dir}/b.md`, large, stamp))).toBe('too_big');
});

/** Nine bytes a line with its end, so a place in it is easily told. */
const LOG = `seq -f 'l %06.0f' 100000 >server.log`;

test('of a larger text comes the part with a line, its start or its end, and where that is', async () => {
  await using at = await start(`${LOG}; printf 'small\\n' >small.log`);
  const read = async (name: string, near: number | 'end') => {
    const { text, stamp, part } = await at.files.read(`${at.home}/${name}`, near);
    expect(stamp).toMatch(/^[0-9a-f]{64}$/);
    const lines = text.split('\n');
    return { part, lines, first: lines[0], last: lines.at(-1) };
  };
  const nameOf = (line: number): string => `l ${String(line).padStart(6, '0')}`;
  const size = 900_000;

  const begin = await read('server.log', 1);
  const shown = begin.lines.length;
  expect(begin).toMatchObject({ first: nameOf(1), last: nameOf(shown) });
  expect(begin.part).toEqual({ line: 1, from: 0, to: shown * 9 - 1, size });
  expect(shown * 9).toBeGreaterThan(MAX_FILE_BYTES - 9);

  // The lines around it, each of them whole.
  const middle = await read('server.log', 50_000);
  const from = middle.part?.line ?? 0;
  expect(middle.first).toBe(nameOf(from));
  expect(middle.last).toBe(nameOf(from + middle.lines.length - 1));
  expect([from > 30_000, from + middle.lines.length > 60_000]).toEqual([true, true]);
  expect(middle.lines[50_000 - from]).toBe(nameOf(50_000));
  expect(middle.part).toMatchObject({ from: (from - 1) * 9, size });

  // A line past the end is the last one, as in a file that is small.
  for (const near of ['end', 100_000, 9_999_999] as const) {
    const { part, lines, first } = await read('server.log', near);
    expect(part).toMatchObject({ to: size, size });
    expect([first, ...lines.slice(-2)]).toEqual([nameOf(part?.line ?? 0), nameOf(100_000), '']);
  }
  // All of it, where that is no more than goes at once; and as before for who does not ask for a part.
  expect(await read('small.log', 'end')).toMatchObject({ part: undefined, lines: ['small', ''] });
  expect(await code(at.files.read(`${at.home}/server.log`))).toBe('too_big');
});

test('lines are counted from a part the page has, as long as that is what the file has there', async () => {
  await using at = await start(LOG);
  const path = `${at.home}/server.log`;
  const { part, stamp, text } = await at.files.read(path, 'end');
  if (part === undefined) expect.unreachable('all of it is here');
  const { line, from, to } = part;
  await at.sshd.shell(`seq -f 'l %06.0f' 100001 101000 >>server.log`);
  const whole = await at.files.read(path, 'end');
  // A number that is wrong shows from where it was counted.
  const seen = { line: line + 5000, from, to, stamp };
  for (const near of ['end', line + 5100, line + 5001, 9_999_999] as const) {
    const got = await at.files.read(path, near, seen);
    const first = Number(got.text.slice(2, 8));
    expect([near, got.part?.line]).toEqual([near, first + 5000]);
  }
  expect(await at.files.read(path, 'end', { ...seen, line })).toEqual(whole);
  // Who does not ask for a part gets none, whatever they have.
  const why = await at.files.read(path, undefined, seen).catch(problemIn);
  expect(why).toMatchObject({ message: expect.stringContaining('up to 256 KB') });
  // What is above it was not counted then.
  expect((await at.files.read(path, 20_000, seen)).text).toContain('l 020000\n');
  for (const other of [
    { ...seen, stamp: '0'.repeat(64) },
    { ...seen, from: from + 9 },
    { ...seen, to: to + 9_000_000 },
    { ...seen, from: 0, to: 900_000 },
    { ...seen, from: to, stamp: EMPTY_STAMP },
  ])
    expect(await at.files.read(path, 'end', other)).toEqual(whole);
  // A new file in its place, as a log gets one each night.
  await at.sshd.shell(`seq -f 'n %06.0f' 50000 >server.log`);
  const anew = await at.files.read(path, 'end', seen);
  expect(anew.text.startsWith(`n ${String(anew.part?.line).padStart(6, '0')}`)).toBe(true);
  expect(text.startsWith(`l ${String(line).padStart(6, '0')}`)).toBe(true);
});

test('a part of one long line is cut between two letters, never in one', async () => {
  // Three bytes each: no limit of ours falls between two of them.
  await using at = await start(`yes '語' | head -n 200000 | tr -d '\\n' >one.json
    { cat one.json; printf '\\nshort\\n'; } >two.json
    { head -c 300000 /dev/zero | tr '\\0' a; printf '\\0'; } >late.bin`);
  const whole = 600_000;
  const begin = await at.files.read(`${at.home}/one.json`, 1);
  expect(/^語+$/.test(begin.text)).toBe(true);
  const to = Buffer.byteLength(begin.text);
  expect(begin.part).toEqual({ line: 1, from: 0, to, size: whole });
  expect(to).toBeGreaterThan(MAX_FILE_BYTES - 3);
  const end = await at.files.read(`${at.home}/one.json`, 'end');
  expect(/^語+$/.test(end.text)).toBe(true);
  expect(end.part).toMatchObject({ line: 1, from: whole - Buffer.byteLength(end.text), to: whole });
  // The end of it is not the short line alone.
  const last = await at.files.read(`${at.home}/two.json`, 'end');
  expect([last.part?.line, last.text.length > 80_000]).toEqual([1, true]);
  expect(last.text.endsWith('語\nshort\n')).toBe(true);
  // Text is told by the part that goes: the rest of it nobody has read.
  expect((await at.files.read(`${at.home}/late.bin`, 1)).text).toMatch(/^a+$/);
  expect(await code(at.files.read(`${at.home}/late.bin`, 'end'))).toBe('not_text');
});

test('a file beyond what a page can look into is refused, also for its end', async () => {
  await using at = await start(`truncate -s ${MAX_LOOK_BYTES + 1} huge.log`);
  for (const near of [1, 'end'] as const) {
    const why = await at.files.read(`${at.home}/huge.log`, near).catch(problemIn);
    expect(why).toMatchObject({ code: 'too_big', message: expect.stringContaining('up to 4 GB') });
  }
});

test('nothing in a file has the stamp a new one is saved over with', async () => {
  await using at = await start('touch new.txt');
  expect((await at.files.read(`${at.home}/new.txt`)).stamp).toBe(EMPTY_STAMP);
});

test('a folder: folders first, by name as a person counts, whatever the names are', async () => {
  await using at = await start(`mkdir -p "x/it's 1/deep" x/src && cd x
    touch file-10 file-2 "$(printf 'new\\nline')" .env -- -rf && ln -s src to-src && ln -s nowhere dead
    mkfifo pipe`);
  const { dir, entries, more } = await at.files.list(`${at.home}/x`);
  expect([dir, more]).toEqual([`${at.home}/x`, false]);
  expect(entries.map(({ name, kind }) => `${kind} ${name}`)).toEqual([
    "dir it's 1",
    'dir src',
    'dir to-src',
    'file -rf',
    'file .env',
    'file file-2',
    'file file-10',
    'file new\nline',
  ]);
  expect((await at.files.list(`${at.home}/x/src`)).entries).toEqual([]);
  expect(await code(at.files.list(`${at.home}/x/file-2`))).toBe('not_found');
});

/** The script by itself, where another `cp` can stand in front of the real one. */
const here = async (setup: string) => {
  const at = await startScript(script, setup);
  return {
    ...at,
    stampOf: async (name: string): Promise<string> =>
      (await at.run(['read', join(at.dir, name), '9999'])).out.split('\n')[0] ?? '',
    write: (name: string, text: string, stamp: string) => {
      const size = String(new TextEncoder().encode(text).length);
      return at.run(['write', join(at.dir, name), stamp, size], text);
    },
  };
};

test('a file whose owner cannot be given to another one is written itself, and stays theirs', async () => {
  // For somebody of the group who does not own the file `cp` ends as if all went well.
  await using at = await here(`printf '#!/bin/sh\\nexit 0\\n' >bin/cp && chmod 755 bin/cp
    printf 'old text' >config && chmod 660 config`);
  const inode = async (): Promise<number> => (await stat(join(at.dir, 'config'))).ino;
  const before = await inode();
  expect(await at.write('config', 'new', await at.stampOf('config'))).toMatchObject({ code: 0 });
  expect(await Bun.file(join(at.dir, 'config')).text()).toBe('new');
  expect(await inode()).toBe(before);
  expect((await readdir(at.dir)).toSorted()).toEqual(['bin', 'config']);
});

test('a list that is cut still says that the folder is a repository', async () => {
  // So many that chance does not put it among the first.
  await using at = await start('mkdir many && cd many && seq 20000 | xargs touch && touch .git');
  const { entries, more } = await at.files.list(`${at.home}/many`);
  expect([entries.length, more]).toEqual([2000, true]);
  expect(entries.filter(({ name }) => name === '.git')).toHaveLength(1);
});

test('a file with two names stays one, and of two saves by both names one is refused', async () => {
  await using at = await here('mkdir x y && printf old >x/a && ln x/a y/b');
  for (let round = 0; round < 10; round += 1) {
    const from = await at.stampOf('x/a');
    const saves = ['x/a', 'y/b'].map(
      async (name) => (await at.write(name, name + round, from)).code,
    );
    expect((await Promise.all(saves)).toSorted((a, b) => a - b)).toEqual([0, 11]);
    expect(await at.stampOf('y/b')).toBe(await at.stampOf('x/a'));
  }
});

test('one that grows while it is read is read up to the limit, and refused', async () => {
  // It has room when it is looked at, and gets longer as the reading begins.
  await using at = await here(`head -c 9000 /dev/zero | tr '\\\\0' a >log
    printf '#!/bin/sh\\nprintf %%02000d 0 >>log\\nexec /usr/bin/head "$@"\\n' >bin/head && chmod 755 bin/head`);
  expect((await at.run(['read', join(at.dir, 'log'), '9999'])).code).toBe(6);
});

test('without the lock, or without room for what was there, nothing is written', async () => {
  await using at = await here(
    `printf old >a && printf '#!/bin/sh\\nexit 1\\n' >bin/flock && chmod 755 bin/flock`,
  );
  const stamp = await at.stampOf('a');
  expect((await at.write('a', 'new', stamp)).code).toBe(1);
  // The copy of the old text finds no room: every `cat` fails, the one that would write as well.
  await Bun.$`cd ${at.dir}/bin && rm flock && printf '#!/bin/sh\nexit 1\n' >cp && cp cp cat && chmod 755 cp cat`.quiet();
  expect((await at.write('a', 'new', stamp)).code).toBe(1);
  expect(await Bun.file(join(at.dir, 'a')).text()).toBe('old');
});

test('of two saves at once one is refused, and one whose answer was lost is no conflict', async () => {
  await using at = await here("printf one >a && printf x >'b' && printf x >$'b\\n'");
  const stamp = await at.stampOf('a');
  for (let round = 0; round < 10; round += 1) {
    const from = await at.stampOf('a');
    const codes = await Promise.all(
      ['first', 'second'].map(async (who) => (await at.write('a', who + round, from)).code),
    );
    expect(codes.toSorted((a, b) => a - b)).toEqual([0, 11]);
  }
  const held = await Bun.file(join(at.dir, 'a')).text();
  const out = `${await at.stampOf('a')}\n${join(at.dir, 'a')}`;
  expect(await at.write('a', held, stamp)).toEqual({ code: 0, out });
  // A name that ends in a new line is not the one without it.
  expect((await at.write('b\n', 'y', await at.stampOf('b\n'))).code).toBe(0);
  expect(await Bun.file(join(at.dir, 'b')).text()).toBe('x');
  expect(await Bun.file(join(at.dir, 'b\n')).text()).toBe('y');
});
