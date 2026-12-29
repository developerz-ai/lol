import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { mkdtemp, readdir, rm, stat } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { MAX_FILE_BYTES } from '@web/protocol';
import { problemIn } from '../problem';
import { filesOf } from './files';
import script from './scripts/files.sh' with { type: 'text' };
import { testLine } from './testing/line';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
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
  const { files: found, more } = await at.files.changed(`${root}/src`);
  expect(more).toBe(false);
  expect(found.map(({ name, state }) => `${state} ${name}`).toSorted()).toEqual([
    'changed b 2.md',
    'changed src/a.ts',
    'gone old.txt',
    'new new/deep/c.ts',
  ]);
  expect(found.find(({ state }) => state === 'gone')?.path).toBe(`${root}/old.txt`);
  expect(await at.files.changed(`${at.home}/plain`)).toEqual({ files: [], more: false });
});

test('an agent at work there is not disturbed: git writes nothing for a look, its index either', async () => {
  // Touched and as it was: a git that may, notes that in its index, and holds the lock for it.
  await using at = await start(`${REPO} touch -d '1 hour ago' src/a.ts b.md old.txt`);
  const index = () => at.sshd.shell('stat -c "%i %Y %Z" shop/.git/index');
  const before = await index();
  expect(await at.files.changed(`${at.home}/shop`)).toEqual({ files: [], more: false });
  expect(await index()).toBe(before);
});

test('a merge that stopped, a file added and gone again, and a repo in the repo', async () => {
  await using at = await start(`${REPO}
    git checkout -qb other && printf 'theirs\\n' >src/a.ts && git rm -q b.md && git commit -qam two
    git checkout -q main && printf 'ours\\n' >src/a.ts && printf 'ours\\n' >b.md && git commit -qam three
    git merge -q other >/dev/null 2>&1
    touch brief && git add brief && rm brief && git init -q inner`);
  const { files: found } = await at.files.changed(`${at.home}/shop`);
  expect(found.map(({ name, state }) => `${state} ${name}`).toSorted()).toEqual([
    'changed b.md',
    'changed src/a.ts',
    'gone brief',
  ]);
});

/** The script by itself, where another `cp` can stand in front of the real one. */
const here = async (setup: string) => {
  const dir = await mkdtemp(join(tmpdir(), 'lol-files-'));
  const run = async (args: readonly string[], input = '') => {
    const ran = Bun.spawn(['bash', '-c', script, 'files', ...args], {
      cwd: dir,
      env: { ...process.env, PATH: `${dir}/bin:${process.env.PATH}` },
      stdin: new TextEncoder().encode(input),
      stderr: 'pipe',
    });
    const out = await new Response(ran.stdout).text();
    return { code: await ran.exited, out };
  };
  await Bun.$`cd ${dir} && mkdir bin && bash -c ${setup}`.quiet();
  const stampOf = async (name: string): Promise<string> =>
    (await run(['read', join(dir, name), '9999'])).out.split('\n')[0] ?? '';
  return {
    dir,
    run,
    stampOf,
    write: (name: string, text: string, stamp: string) =>
      run(['write', join(dir, name), stamp, String(new TextEncoder().encode(text).length)], text),
    [Symbol.asyncDispose]: () => rm(dir, { recursive: true, force: true }),
  };
};

test('a file whose owner cannot be given to another one is written itself, and stays theirs', async () => {
  // As `cp` ends for somebody of the group who does not own the file.
  await using at = await here(`printf '#!/bin/sh\\nexit 1\\n' >bin/cp && chmod 755 bin/cp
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

test('of more than a thousand the first are told, and that there are more', async () => {
  await using at = await start(`${REPO} seq -f 'n%g' 1100 | xargs touch`);
  const { files, more } = await at.files.changed(`${at.home}/shop`);
  expect([files.length, more]).toEqual([1000, true]);
});

test('a git that gives up is told as that, and never as a folder without changes', async () => {
  await using at =
    await here(`printf '#!/bin/sh\\ncase "$*" in *status*) exit 124; esac; pwd\\n' >bin/git
    chmod 755 bin/git`);
  expect((await at.run(['changed', at.dir])).code).toBe(1);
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
