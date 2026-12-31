import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { MAX_LOOK_BYTES, MAX_PART_BYTES } from '@web/protocol';
import { problemIn } from '../problem';
import { bytesOf, whenRead } from './bytes';
import script from './scripts/bytes.sh' with { type: 'text' };
import { testLine } from './testing/line';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const start = async (setup: string) => {
  const sshd = await startSshd();
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  await sshd.shell(setup);
  const home = (await sshd.shell('pwd')).trim();
  return {
    sshd,
    home,
    read: bytesOf(box.line),
    [Symbol.asyncDispose]: async () => {
      box[Symbol.dispose]();
      await sshd[Symbol.asyncDispose]();
    },
  };
};

const code = (work: Promise<unknown>): Promise<string | undefined> =>
  work.then(
    () => 'it worked',
    (thrown: unknown) => problemIn(thrown)?.code,
  );

/** Every byte there is, so that one that a text would lose shows. */
const ALL = Buffer.from(Uint8Array.from({ length: 1000 }, (_, at) => (at * 7) % 256));

test('a file that became another one while it was read is refused, and nothing of it is mixed', async () => {
  await using at = await start(`printf 'the old one' >a.bin && ln -s a.bin link`);
  const path = `${at.home}/a.bin`;
  const { stamp, size } = await at.read(path, { at: 0, length: 4 });
  expect(size).toBe(11);
  await at.sshd.shell(`printf 'the new' >a.bin`);
  expect(await code(at.read(path, { at: 4, length: 4, stamp }))).toBe('changed');
  // Another file in its place, as an editor saves it: as long as the last one, and it is seen.
  const second = await at.read(`${at.home}/link`, { at: 0, length: 4 });
  await at.sshd.shell(`printf 'xxx yyy' >b.bin && touch -r a.bin b.bin && mv b.bin a.bin`);
  const late = at.read(`${at.home}/link`, { at: 0, length: 4, stamp: second.stamp });
  expect(await code(late)).toBe('changed');
  // Written over in its place, as long as before, and its time put back.
  const third = await at.read(path, { at: 0, length: 4 });
  await at.sshd.shell(
    `touch -r a.bin time && printf 'zzz yyy' | dd of=a.bin conv=notrunc status=none && touch -r time a.bin`,
  );
  const again = at.read(path, { at: 4, length: 4, stamp: third.stamp });
  expect(await code(again)).toBe('changed');
});

test('any part of it, byte for byte, fewer at the end and none after it', async () => {
  await using at = await start(`printf %s '${ALL.toString('base64')}' | base64 -d >"it's a.bin"
    : >empty`);
  const path = `${at.home}/it's a.bin`;
  const part = async (from: number, length: number) => {
    const { bytes, size } = await at.read(path, { at: from, length });
    expect(size).toBe(ALL.length);
    return Buffer.from(bytes, 'base64');
  };
  expect(await part(0, 1000)).toEqual(ALL);
  expect(await part(1, 2)).toEqual(ALL.subarray(1, 3));
  expect(await part(990, 100)).toEqual(ALL.subarray(990));
  expect(await part(1000, 10)).toHaveLength(0);
  expect(await part(0, 0)).toHaveLength(0);
  expect(await at.read(`${at.home}/empty`, { at: 0, length: 9 })).toMatchObject({
    bytes: '',
    size: 0,
  });
});

test('the stamp has a point in its numbers, whatever the language of the server has', async () => {
  // As a stat with German around it, which the machine of the tests may not have.
  await using at = await start(`printf one >a
    printf '#!/bin/sh\\n[ "$LC_ALL" = C ] && exec /usr/bin/stat "$@"; /usr/bin/stat "$@" | tr . ,\\n' >bin/stat
    chmod 755 bin/stat`);
  const { stamp } = await at.read(`${at.home}/a`, { at: 0, length: 1 });
  expect(stamp).toMatch(/^[\d.-]+$/);
});

test('of a link it is said where the file really is, once, whatever that is called', async () => {
  await using at = await start(`mkdir -p data app "$(printf 'od d\\n1')" && printf one >data/a.db
    ln -s ../data/a.db app/a.db && ln -s app/a.db twice && ln -s data folder
    printf two >"$(printf 'od d\\n1/é')" && ln -s "$(printf 'od d\\n1/é')" odd`);
  const where = async (name: string, stamp?: string) =>
    (await at.read(`${at.home}/${name}`, { at: 0, length: 9, ...(stamp && { stamp }) })).path;
  const real = await at.sshd.shell('pwd -P').then((said) => said.trim());
  expect(await where('app/a.db')).toBe(`${real}/data/a.db`);
  expect(await where('twice')).toBe(`${real}/data/a.db`);
  expect(await where('folder/a.db')).toBe(`${real}/data/a.db`);
  expect(await where('odd')).toBe(`${real}/od d\n1/é`);
  // One that is no link is where it was asked for, and nothing more is said.
  const own = await at.read(`${real}/data/a.db`, { at: 0, length: 9 });
  expect(own).toEqual({ bytes: btoa('one'), size: 3, stamp: own.stamp });
  // With the later parts nobody asks for it.
  expect(await where('app/a.db', own.stamp)).toBeUndefined();
});

test('what is not there, no file, or not allowed is said, and too much is not asked for', async () => {
  await using at = await start(
    `mkdir dir && printf secret >locked && chmod 0 locked && mkfifo pipe`,
  );
  const read = (name: string, part = { at: 0, length: 1 }) =>
    code(at.read(name.startsWith('/') ? name : `${at.home}/${name}`, part));
  expect([await read('gone'), await read('dir'), await read('pipe')]).toEqual([
    'not_found',
    'not_found',
    'not_found',
  ]);
  if (process.getuid?.() !== 0) expect(await read('locked')).toBe('not_allowed');
  for (const bad of ['relative', '/a\0b', `/${'a'.repeat(5000)}`]) {
    expect(await code(at.read(bad, { at: 0, length: 1 }))).toBe('invalid');
  }
  expect(await read('locked', { at: 0, length: MAX_PART_BYTES + 1 })).toBe('too_big');
  expect(await read('locked', { at: MAX_LOOK_BYTES, length: 1 })).toBe('too_big');
});

test('one that shrinks in the middle of a part is refused, not padded', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'lol-bytes-'));
  try {
    // Shorter as soon as the reading begins.
    await Bun.$`cd ${dir} && mkdir bin && printf 'one two three' >a`.quiet();
    await Bun.write(
      join(dir, 'bin/tail'),
      '#!/bin/sh\nprintf one >"$LOL_FILE"\nexec /usr/bin/tail "$@"\n',
    );
    await Bun.$`chmod 755 ${dir}/bin/tail`;
    const env = { ...process.env, PATH: `${dir}/bin:${process.env.PATH}`, LOL_FILE: `${dir}/a` };
    const ran = Bun.spawn(['bash', '-c', script, 'bytes', `${dir}/a`, '4', '100', ''], { env });
    expect(await ran.exited).toBe(11);
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

test('an answer that is none is a failure of the server, and no empty file', async () => {
  const say = (ran: { code: number; out: string }) =>
    bytesOf({ run: async () => ({ err: '', ...ran }) })('/a', { at: 0, length: 1 });
  expect(await code(say({ code: 0, out: 'bash: something\n' }))).toBe('box_failed');
  expect(await code(say({ code: 1, out: '' }))).toBe('box_failed');
});

test('the next part waits until the page has read the last one, and never comes for one that left', async () => {
  const page = { waiting: 200_000, gone: false };
  let reads = 0;
  const read = async () => {
    reads += 1;
    return 'a part';
  };
  const next = whenRead(page, read);
  await Bun.sleep(40);
  expect(reads).toBe(0);
  page.waiting = 10;
  expect(await next).toBe('a part');
  expect(await code(whenRead({ waiting: 0, gone: true }, read))).toBe('bad_token');
  expect(reads).toBe(1);
});
