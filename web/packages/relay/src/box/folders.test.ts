import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { MAX_UPLOAD_BYTES } from '@web/protocol';
import { cloneRepo, listDirs, putFile, repoName, safeName } from './folders';
import { testLine } from './testing/line';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const start = async () => {
  const sshd = await startSshd();
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  return {
    sshd,
    line: box.line,
    [Symbol.asyncDispose]: async () => {
      box[Symbol.dispose]();
      await sshd[Symbol.asyncDispose]();
    },
  };
};

const stream = (text: string): ReadableStream<Uint8Array> =>
  new Response(text).body as ReadableStream<Uint8Array>;

test('a repo is org/repo and nothing a shell or git would take for more', () => {
  for (const bad of ['shop', 'a/b/c', '../x', 'a/..', '-u/x', 'a/b;id', '$(id)/x', 'a/b --x', '']) {
    expect(() => repoName(bad)).toThrow('no GitHub repo');
  }
  for (const good of [
    'acme/shop',
    'https://github.com/acme/shop.git',
    'git@github.com:acme/shop.git',
    'github.com/acme/shop/',
  ]) {
    expect(repoName(good)).toBe('acme/shop');
  }
  expect(repoName('acme/.github')).toBe('acme/.github');
});

test('a name of an upload is only a name', () => {
  expect(safeName('../../etc/passwd')).toBe('passwd');
  expect(safeName('C:\\Users\\me\\Screen shot (1).png')).toBe('Screen-shot-1-.png');
  expect(safeName('.bashrc')).toBe('bashrc');
  expect(safeName('$(id) `x`\n.txt')).toBe('id-x-.txt');
  expect(safeName('///')).toBe('file');
  expect(safeName('Übersicht.pdf')).toBe('Übersicht.pdf');
  expect(Buffer.byteLength(safeName(`${'🚀é'.repeat(200)}.jpeg`))).toBeLessThan(255);
});

test('the folders, the one used last first, each with its branch', async () => {
  await using at = await start();
  await at.sshd.shell(`
    mkdir -p workspace/acme/shop workspace/acme/tree workspace/acme/plain "workspace/x/it's 1" notes
    mkdir -p workspace/tool api
    git -c init.defaultBranch=main init -q workspace/acme/shop
    git -c init.defaultBranch=dev init -q workspace/tool
    git -c init.defaultBranch=main init -q api
    # A second branch of api as git keeps one: a file that names its directory.
    mkdir -p api/.git/trees/one && echo 'ref: refs/heads/feat/tree' >api/.git/trees/one/HEAD
    echo "gitdir: $HOME/api/.git/trees/one" >workspace/acme/tree/.git
    find workspace api notes -exec touch -h -d @1700000000 {} +
    touch -d @1700000300 workspace/tool/.git/HEAD
    touch -d @1700000200 workspace/acme/shop/.git/HEAD
    mkdir -p .lol/web/one && echo "$HOME/notes" >.lol/web/one/dir
    touch -d @1700000100 .lol/web/one/dir
    # A task that is closed was work in its folder all the same; the latest one counts.
    mkdir -p .lol/web/two .lol/web/three && touch .lol/web/two/closed .lol/web/three/closed
    echo "$HOME/api" | tee .lol/web/two/dir >.lol/web/three/dir
    touch -d @1700000400 .lol/web/three/dir && touch -d @1700000500 .lol/web/two/dir`);
  const dirs = await listDirs(at.line, at.sshd.home);
  expect(
    dirs.map(({ name, branch, usedAt }) => [name, branch, usedAt / 1000 - 1700000000]),
  ).toEqual([
    ['api', 'main', 500],
    ['workspace/tool', 'dev', 300],
    ['acme/shop', 'main', 200],
    ['notes', null, 100],
    ['acme/plain', null, 0],
    ['acme/tree', 'feat/tree', 0],
    ["x/it's 1", null, 0],
  ]);
  expect(dirs[1]?.path).toBe(`${at.sshd.home}/workspace/tool`);
});

test('no folders is no error', async () => {
  await using at = await start();
  expect(await listDirs(at.line, at.sshd.home)).toEqual([]);
});

/** A git that clones from the home, as no test reaches GitHub. */
const FAKE_GIT = `#!/bin/bash
if [[ $1 == clone ]]; then
  echo "$3" >>"$HOME/cloned"
  [[ $3 == *acme/shop.git ]] || { echo 'fatal: could not read Username' >&2; exit 128; }
  exec /usr/bin/git clone -q "$HOME/origin" "$4"
fi
exec /usr/bin/git "$@"
`;

test('a clone goes to its place, once, and a failed one leaves nothing', async () => {
  await using at = await start();
  await at.sshd.write('bin/git', FAKE_GIT, 0o755);
  await at.sshd.shell(
    'git -c init.defaultBranch=main init -q origin; cd origin; git -c user.name=a -c user.email=a@example.com commit -q --allow-empty -m x',
  );
  await expect(cloneRepo(at.line, at.sshd.home, 'acme/secret')).rejects.toThrow('does not show');
  expect(await at.sshd.shell('ls -A workspace/acme')).toBe('');
  const dir = await cloneRepo(at.line, at.sshd.home, 'acme/shop');
  expect(dir).toMatchObject({ name: 'acme/shop', branch: 'main' });
  await cloneRepo(at.line, at.sshd.home, 'acme/shop');
  expect((await at.sshd.read('cloned'))?.trim().split('\n')).toHaveLength(2);
  await at.sshd.shell('mkdir -p workspace/acme/old && touch workspace/acme/old/x');
  await expect(cloneRepo(at.line, at.sshd.home, 'acme/old')).rejects.toThrow('no git repo');
});

test('an upload goes where git does not see it, and overwrites nothing', async () => {
  await using at = await start();
  await at.sshd.shell(`
    mkdir -p shop plain .lol/web/one .lol/web/two
    git init -q shop && echo tmp/ >shop/.gitignore
    echo "$HOME/shop" >.lol/web/one/dir
    echo "$HOME/plain" >.lol/web/two/dir`);
  const put = (session: string, name: string, text: string) =>
    putFile(at.line, session, name, stream(text), text.length);
  expect((await put('one', 'a b.png', 'first')).path).toBe('tmp/lol/uploads/a-b.png');
  expect((await put('one', 'a b.png', 'second')).path).toBe('tmp/lol/uploads/a-b-2.png');
  expect(await at.sshd.read('shop/tmp/lol/uploads/a-b.png')).toBe('first');
  expect(await at.sshd.read('shop/tmp/lol/uploads/a-b-2.png')).toBe('second');
  expect(await at.sshd.shell('git -C shop status --short')).toBe('?? .gitignore\n');
  const path = `${at.sshd.home}/.lol/web/two/uploads/x`;
  expect((await put('two', 'x', 'third')).path).toBe(path);
  expect(await at.sshd.shell('ls -A shop/tmp/lol/uploads plain')).toBe(
    'plain:\n\nshop/tmp/lol/uploads:\na-b-2.png\na-b.png\n',
  );
  await expect(put('none', 'x', 'y')).rejects.toThrow();
});

test('a file over the limit is refused before it goes anywhere', async () => {
  const run = () => Promise.reject(new DOMException('it went to the server'));
  await expect(putFile({ run }, 'one', 'x', stream(''), MAX_UPLOAD_BYTES + 1)).rejects.toThrow(
    '25 MB at most',
  );
});

test('a file goes on as it comes, and one that is cut off leaves nothing', async () => {
  await using at = await start();
  await at.sshd.shell('mkdir -p plain .lol/web/one && echo "$HOME/plain" >.lol/web/one/dir');
  const chunk = new Uint8Array(1024 * 1024);
  const parts = () => at.sshd.shell('cat .lol/web/one/uploads/.part.* 2>/dev/null | wc -c');
  // The next megabyte is there only once the box has the one before: nothing is collected here.
  let given = 0;
  const body = new ReadableStream<Uint8Array>(
    {
      pull: async (to) => {
        while (given > 0 && Number(await parts()) < given) await Bun.sleep(5);
        if (given === 3 * chunk.length) return to.close();
        given += chunk.length;
        to.enqueue(chunk);
      },
    },
    { highWaterMark: 0 },
  );
  const { path } = await putFile(at.line, 'one', 'big', body, 3 * chunk.length);
  expect(await at.sshd.shell(`stat -c %s ${path}`)).toBe(`${3 * chunk.length}\n`);
  await expect(putFile(at.line, 'one', 'cut', stream('half'), 8)).rejects.toThrow('cut off');
  const gone = new ReadableStream<Uint8Array>({
    pull: (to) => to.error(new DOMException('the phone is gone')),
  });
  await expect(putFile(at.line, 'one', 'gone', gone, 8)).rejects.toThrow('phone is gone');
  while ((await at.sshd.shell('ls -A .lol/web/one/uploads')) !== 'big\n') await Bun.sleep(5);
});
