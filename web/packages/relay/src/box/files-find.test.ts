// Names on a real server: which of the paths that somebody printed are there, and all there are.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { MOST_NAMES } from '@web/protocol';
import { problemIn } from '../problem';
import { filesOf } from './files';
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
  git -c init.defaultBranch=main init -q shop && mkdir -p shop/web/app shop/src/deep plain && cd shop
  touch README.md web/app/a.ts web/README.md src/b.ts ../plain/note.txt
`;

test('a printed path is looked for from the folder one is in, up to the root of its repository', async () => {
  await using at = await start(REPO);
  const shop = `${at.home}/shop`;
  const file = (path: string) => ({ path: `${shop}/${path}`, kind: 'file', root: shop }) as const;
  const found = await at.files.find(
    [`${shop}/web/app`],
    ['a.ts', 'app/a.ts', 'README.md', './src/b.ts', '../../src/./b.ts', 'src', 'src/none.ts'],
  );
  expect(found).toEqual([
    file('web/app/a.ts'),
    file('web/app/a.ts'),
    file('web/README.md'),
    file('src/b.ts'),
    file('src/b.ts'),
    { path: `${shop}/src`, kind: 'dir', root: `${shop}/src` },
    null,
  ]);
});

test('no further than the repository, and outside of one in that folder alone', async () => {
  await using at = await start(REPO);
  const { home } = at;
  expect(await at.files.find([`${home}/shop/web`], ['plain/note.txt', 'note.txt'])).toEqual([
    null,
    null,
  ]);
  const note = { path: `${home}/plain/note.txt`, kind: 'file', root: `${home}/plain` } as const;
  // The second folder counts where the first has none.
  expect(await at.files.find([`${home}/shop`, `${home}/plain`], ['note.txt'])).toEqual([note]);
  expect(await at.files.find([`${home}/plain`], ['shop/README.md'])).toEqual([null]);
  // These need no folder.
  expect(await at.files.find([], ['~/plain/note.txt', note.path, 'note.txt'])).toEqual([
    note,
    note,
    null,
  ]);
});

test('above a link is above what it leads to, as a program finds it', async () => {
  await using at = await start(`mkdir -p repo/.git other/sub && cd repo && ln -s ../other/sub link
    touch a.ts ../other/a.ts ../other/b.ts b.ts c.ts
    mkdir -m 600 ../other/shut`);
  const { home } = at;
  const paths = ['link/../a.ts', 'link/..', '../other/../repo/b.ts', 'none/../b.ts'];
  // Not there, whatever is called so beside the link; and nobody can say what is in a shut one.
  const none = ['link/../c.ts', 'link/../shut/etc'];
  expect(await at.files.find([`${home}/repo`], none)).toEqual([null, null]);
  expect((await at.files.find([`${home}/repo`], paths)).map((each) => each?.path)).toEqual([
    ...[`${home}/other/a.ts`, `${home}/other`],
    ...[`${home}/repo/b.ts`, `${home}/repo/b.ts`],
  ]);
});

test('a path is a word and never a command, whatever is in it, and only files and folders count', async () => {
  await using at =
    await start(`mkdir -p x && cd x && touch -- "it's a.ts" '$(touch ran).ts' -n '*.ts' "$(printf 'a\\nb.ts')"
    mkfifo pipe && ln -s x.ts dead && ln -s "it's a.ts" link.ts`);
  const dir = `${at.home}/x`;
  const names = ["it's a.ts", '$(touch ran).ts', '-n', '*.ts', 'a\nb.ts', 'link.ts'];
  const found = await at.files.find(
    [dir],
    [...names, '`touch ran`', '; touch ran', 'pipe', 'dead'],
  );
  expect(found.map((each) => each?.path)).toEqual([
    ...names.map((name) => `${dir}/${name}`),
    ...Array.from({ length: 4 }, () => undefined),
  ]);
  expect(await at.sshd.shell('ls x | grep -c ran')).toBe('1\n');
  expect(await at.files.find([dir], [])).toEqual([]);
  for (const bad of ['', 'a\0b', 'a'.repeat(5000)]) {
    expect(await code(at.files.find([dir], [bad]))).toBe('invalid');
  }
  expect(await code(at.files.find(['relative'], ['a']))).toBe('invalid');
});

test('the names of a repository: what git has or would take, odd ones as they are', async () => {
  await using at = await start(`${REPO}
    printf 'dist\\n' >.gitignore && mkdir -p dist && touch dist/out.js 'a b.md' "$(printf 'new\\nline')" ü.txt
    git add . && touch src/new.ts && git init -q inner && touch inner/x`);
  const { names, more } = await at.files.names(`${at.home}/shop`);
  expect(more).toBe(false);
  expect(names.toSorted()).toEqual(
    [
      '.gitignore',
      'README.md',
      'a b.md',
      'new\nline',
      'src/b.ts',
      'src/new.ts',
      'web/README.md',
      'web/app/a.ts',
      'ü.txt',
    ].toSorted(),
  );
  expect((await at.files.names(`${at.home}/shop/web`)).names.toSorted()).toEqual([
    'README.md',
    'app/a.ts',
  ]);
  // Somebody went there: what git ignores is what they look at.
  expect((await at.files.names(`${at.home}/shop/dist`)).names).toEqual(['out.js']);
});

test('a repository in it that git knows has its files listed, and no folder is told as a file', async () => {
  await using at = await start(`${REPO}
    git() { command git -c user.name=me -c user.email=me@example.com -c protocol.file.allow=always "$@"; }
    git init -q ../lib && touch ../lib/lib.ts && git -C ../lib add . && git -C ../lib commit -qm lib
    git add . && git submodule --quiet add ../lib vendor/lib && git submodule --quiet add ../lib empty
    git submodule --quiet deinit -f empty
    ln -s src code && ln -s README.md docs.md && ln -s nowhere dead && git add . && git rm -q --cached src/b.ts
    touch gone.ts && git add gone.ts && rm gone.ts`);
  const { names, more } = await at.files.names(`${at.home}/shop`);
  expect(more).toBe(false);
  expect(names.toSorted()).toEqual([
    ...['.gitmodules', 'README.md', 'docs.md', 'src/b.ts', 'vendor/lib/lib.ts', 'web/README.md'],
    'web/app/a.ts',
  ]);
});

test('outside of a repository all but what programs keep for themselves', async () => {
  await using at = await start(`mkdir -p p/src p/node_modules/x p/.cache p/sub/.git
    touch p/a p/src/b p/node_modules/x/c p/.cache/d p/sub/.git/e p/sub/f && ln -s a p/link`);
  expect((await at.files.names(`${at.home}/p`)).names.toSorted()).toEqual(['a', 'src/b', 'sub/f']);
  expect(await code(at.files.names(`${at.home}/p/a`))).toBe('not_found');
  expect(await code(at.files.names('p'))).toBe('invalid');
});

test('of too many the first are told, each one whole, and that there are more', async () => {
  const count = MOST_NAMES + 7;
  await using at = await start(`mkdir many && cd many && seq -f 'n%06g' ${count} | xargs touch`);
  const { names, more } = await at.files.names(`${at.home}/many`);
  expect([names.length, more]).toEqual([MOST_NAMES, true]);
  expect(names.every((name) => /^n\d{6}$/.test(name))).toBe(true);
});

test('a file that a merge left open counts once', async () => {
  // Git has it three times; with all others it is one more than are told.
  await using at = await start(`git init -q open && cd open && touch a
    blob=$(git hash-object -w a) && printf "100644 $blob %s\ta\n" 1 2 3 | git update-index --index-info
    seq -f 'n%06g' ${MOST_NAMES} | xargs touch`);
  const { names, more } = await at.files.names(`${at.home}/open`);
  expect([names.length, new Set(names).size, more]).toEqual([MOST_NAMES, MOST_NAMES, true]);
});

test('a name that was cut in two is left out', async () => {
  const says = (out: string) =>
    filesOf({ run: async () => ({ code: 0, out, err: '' }) }).names('/w');
  expect(await says('a\0b\0')).toEqual({ names: ['a', 'b'], more: false });
  expect(await says('')).toEqual({ names: [], more: false });
  // Time was up in the middle of the third.
  expect(await says('a\0b\0src/hal\0/')).toEqual({ names: ['a', 'b'], more: true });
  const each = `${'x'.repeat(4000)}\0`;
  const { names, more } = await says(each.repeat(1100).slice(0, 4 * 1024 * 1024));
  expect([names.length, new Set(names).size, more]).toEqual([1048, 1, true]);
});
