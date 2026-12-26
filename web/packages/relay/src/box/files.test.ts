import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { MAX_FILE_BYTES } from '@web/protocol';
import { problemIn } from '../problem';
import { filesOf } from './files';
import { testLine } from './testing/line';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(30_000);
afterAll(closeLeft);

const start = async (script: string) => {
  const sshd = await startSshd();
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  await sshd.shell(script);
  const home = (await sshd.shell('pwd')).trim();
  return {
    sshd,
    home,
    files: filesOf(box.line),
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

const REPO = `
  git -c init.defaultBranch=main init -q shop && cd shop
  git config user.email a@example.com && git config user.name a
  mkdir -p src && printf 'one\\n' >src/a.ts && printf 'two\\n' >b.md && printf 'x' >old.txt
  git add . && git commit -qm one
`;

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
  const large = 'ü'.repeat(MAX_FILE_BYTES / 2 + 1);
  expect(await code(at.files.write(`${dir}/b.md`, large, stamp))).toBe('too_big');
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

test('what git sees changed, from any folder of the repo, and nothing outside of one', async () => {
  await using at = await start(`${REPO}
    printf 'more\\n' >>src/a.ts && rm old.txt && mkdir -p new/deep && touch new/deep/c.ts
    git mv b.md 'b 2.md' && mkdir -p ~/plain`);
  const root = `${at.home}/shop`;
  const found = await at.files.changed(`${root}/src`);
  expect(found.map(({ name, state }) => `${state} ${name}`).toSorted()).toEqual([
    'changed b 2.md',
    'changed src/a.ts',
    'gone old.txt',
    'new new/deep/c.ts',
  ]);
  expect(found.find(({ state }) => state === 'gone')?.path).toBe(`${root}/old.txt`);
  expect(await at.files.changed(`${at.home}/plain`)).toEqual([]);
  // An agent at work there is not disturbed: its git finds no lock and no other index.
  expect(await at.sshd.shell('ls shop/.git/index.lock 2>/dev/null; echo none')).toBe('none\n');
});
