// What git says of the files on a real server: what is changed, with its lines and its times, what the
// last commit has, and that back in its place.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { type ChangedFile, MAX_FILE_BYTES } from '@web/protocol';
import { problemIn } from '../problem';
import { readChanged } from './git';
import script from './scripts/git.sh' with { type: 'text' };
import { code, startScript as here, REPO, startFiles as start } from './testing/files';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const NONE = { files: [], more: false };
/** `changed src/a.ts +1 -0`, and `was > name` of a renamed one. */
const said = ({ state, name, was, added, removed, isConflict }: ChangedFile): string => {
  const names = was === undefined ? name : `${was} > ${name}`;
  const lines = added === undefined ? '' : ` +${added} -${removed}`;
  return `${isConflict ? 'conflict ' : ''}${state} ${names}${lines}`;
};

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
  expect(await at.files.changed(`${at.home}/plain`)).toEqual(NONE);
  expect(await at.files.changed(`${at.home}/none`)).toEqual(NONE);
});

test('an agent at work there is not disturbed: git writes nothing for a look, its index either', async () => {
  // Touched and as it was: a git that may, notes that in its index, and holds the lock for it.
  await using at = await start(`${REPO} touch -d '1 hour ago' src/a.ts b.md old.txt`);
  const index = () => at.sshd.shell('stat -c "%i %Y %Z" shop/.git/index');
  const before = await index();
  expect(await at.files.changed(`${at.home}/shop`)).toMatchObject(NONE);
  expect(await index()).toBe(before);
});

test('a merge that stopped, a file added and gone again, and a repo in the repo', async () => {
  await using at = await start(`${REPO}
    git checkout -qb other && printf 'theirs\\n' >src/a.ts && git rm -q b.md && git commit -qam two
    git checkout -q main && printf 'ours\\n' >src/a.ts && printf 'ours\\n' >b.md && git commit -qam three
    git merge -q other >/dev/null 2>&1
    touch brief && git add brief && rm brief && git init -q inner`);
  const { files: found } = await at.files.changed(`${at.home}/shop`);
  expect(found.map(said).toSorted()).toEqual([
    'conflict changed b.md',
    'conflict changed src/a.ts +4 -0',
    'gone brief',
  ]);
  // Somebody settles it by taking the file away.
  await at.sshd.shell('rm shop/b.md');
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.map(said)).toContain('conflict gone b.md +0 -1');
});

test('of more than a thousand the first are told, and that there are more', async () => {
  await using at = await start(`${REPO} seq -f 'n%g' 1100 | xargs touch`);
  const { files, more } = await at.files.changed(`${at.home}/shop`);
  expect([files.length, more]).toEqual([1000, true]);
});

test('a git that gives up is told as that, and never as a folder without changes', async () => {
  await using at = await here(
    script,
    `printf '#!/bin/sh\\ncase "$*" in *status*) exit 124; esac; pwd\\n' >bin/git
    chmod 755 bin/git`,
  );
  expect((await at.run(['changed', at.dir])).code).toBe(1);
});

test('lines are counted as git does, of new files too, and times are of the last write', async () => {
  await using at = await start(`${REPO}
    seq 9 >moved.txt && printf 'a\\0b' >pic && git add . && git commit -qm two
    printf 'more\\nstill more' >>src/a.ts && rm old.txt && git mv moved.txt 'to here.txt'
    echo 10 >>'to here.txt' && printf 'a\\0c' >pic && chmod +x b.md
    printf 'one\\ntwo' >new.txt && printf 'x\\0' >new.bin && : >empty && ln -s /dev/zero endless
    head -c ${MAX_FILE_BYTES + 1} /dev/zero | tr '\\0' '\\n' >long.txt
    touch -d '2026-01-02 03:04:05.678 UTC' new.txt`);
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.map(said).toSorted()).toEqual([
    'changed b.md +0 -0',
    'changed moved.txt > to here.txt +1 -0',
    'changed pic',
    'changed src/a.ts +2 -0',
    'gone old.txt +0 -1',
    'new empty +0 -0',
    'new endless',
    'new long.txt',
    'new new.bin',
    'new new.txt +2 -0',
  ]);
  expect(files.find(({ name }) => name === 'new.txt')?.at).toBe(Date.UTC(2026, 0, 2, 3, 4, 5, 678));
  expect(files.find(({ name }) => name === 'old.txt')).not.toHaveProperty('at');
  for (const { state, at: time } of files)
    if (state !== 'gone') expect(time).toBeGreaterThan(1.7e12);
});

test('no name moves another one, whatever is in it', async () => {
  const odd = [
    'new\nline',
    '"quoted"',
    ' a b ',
    '? c',
    '1 .M x',
    '# branch.head no',
    '-n',
    '-',
    '*',
  ];
  const words = odd.map((name) => `'${name}'`).join(' ');
  await using at = await start(`${REPO}
    for name in ${words}; do printf 'one\\n' >"$name"; done; git add -A . && git commit -qm odd
    for name in ${words}; do printf 'two\\n' >>"$name"; done
    mkdir more && cd more && for name in ${words}; do printf '1\\n2\\n3' >"$name"; done
    git mv ../b.md $'was\\nit' && git mv ../old.txt '? old' && printf x >$'bad\\xff' && printf y >$'bad\\xfe\\n'`);
  const { files, repo } = await at.files.changed(`${at.home}/shop`);
  expect(repo?.branch).toBe('main');
  expect(files.map(said).toSorted()).toEqual(
    [
      ...odd.map((name) => `changed ${name} +1 -0`),
      ...odd.map((name) => `new more/${name} +3 -0`),
      'changed b.md > more/was\nit +0 -0',
      'changed old.txt > more/? old +0 -0',
      'new more/bad\ufffd',
      'new more/bad\ufffd\n',
    ].toSorted(),
  );
  expect(files.every(({ at: time }) => time !== undefined)).toBe(true);
});

test('where the branch stands: beside another one, alone, on none, and before a first commit', async () => {
  await using at = await start(`${REPO}
    git init -q --bare ../far.git && git remote add origin ../far.git && git push -qu origin main
    git commit -q --allow-empty -m two && git commit -q --allow-empty -m three
    git -c init.defaultBranch=main init -q ../fresh && printf 'a\\n' >../fresh/a && cd ../fresh && git add a
    printf 'b\\n' >b`);
  const root = `${at.home}/shop`;
  const repo = async (dir = root) => (await at.files.changed(dir)).repo;
  const commit = (await at.sshd.shell('git -C shop rev-parse HEAD')).slice(0, 7);
  const main = { root, branch: 'main', commit, upstream: 'origin/main', ahead: 2, behind: 0 };
  expect(await repo()).toEqual(main);
  await at.sshd.shell('cd shop && git push -q && git reset -q --hard HEAD~1');
  expect(await repo()).toMatchObject({ upstream: 'origin/main', ahead: 0, behind: 1 });
  // It was merged, and the branch deleted there: from then on it is nowhere but here.
  await at.sshd.shell('cd shop && git update-ref -d refs/remotes/origin/main');
  expect(await repo()).toMatchObject({ upstream: null, ahead: 0, behind: 0 });
  await at.sshd.shell('cd shop && git checkout -q --detach');
  expect(await repo()).toMatchObject({ branch: null, upstream: null });
  const fresh = await at.files.changed(`${at.home}/fresh`);
  expect(fresh.repo).toMatchObject({ branch: 'main', commit: null, upstream: null });
  expect(fresh.files.map(said)).toEqual(['new a', 'new b +1 -0']);
});

test('taken out of git and still there is one file, and so is one renamed and deleted', async () => {
  await using at = await start(`${REPO}
    git rm -q --cached b.md && git mv old.txt newer.txt && rm newer.txt
    git -C . init -q lib && git -C lib -c user.name=a -c user.email=a@b.c commit -q --allow-empty -m lib
    git -c advice.addEmbeddedRepo=false add lib && git commit -qm lib -- lib && touch lib/x`);
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.map(said).toSorted()).toEqual(['changed b.md', 'changed lib', 'gone old.txt +0 -1']);
});

test('names come without the lines when counting takes too long, and none is made up', async () => {
  await using at = await here(
    script,
    `git init -q . && git config user.name a && git config user.email a@b.c && printf bin >.gitignore
    printf 'a\\n' >a && git add . && git commit -qm one && printf 'b\\n' >>a && printf 'n\\n' >n
    printf '#!/bin/sh\\ncase "$*" in *numstat*) printf "1\\\\t2\\\\ta\\\\0"; exec sleep 60; esac; exec /usr/bin/git "$@"\\n' >bin/git
    chmod 755 bin/git`,
  );
  const began = performance.now();
  const { code: end, out } = await at.run(['changed', at.dir, '99', '999', '999']);
  expect(performance.now() - began).toBeLessThan(8000);
  expect(end).toBe(0);
  expect(readChanged(out).files.map(said)).toEqual(['changed a', 'new n +1 -0']);
});

test('what the last commit has of a file, also where the file and its folder are gone', async () => {
  await using at = await start(`${REPO}
    mkdir -p 'deep/er x' && printf 'ü\\n' >$'deep/er x/new\\nline' && printf 'a\\r\\nb\\r\\n' >w.bat && : >none
    printf '*.bat text eol=crlf\\n' >.gitattributes && printf 'a\\0' >nul
    head -c ${MAX_FILE_BYTES + 1} /dev/zero | tr '\\0' a >large && ln -s src/a.ts link
    git init -q inner && printf 'in\\n' >inner/i && git -C inner add i
    git -C inner -c user.name=a -c user.email=a@b.c commit -qm in
    printf 'inner\\n' >.gitignore && git add . && git commit -qm two && rm -r deep && printf 'two\\n' >src/a.ts
    git mv b.md c.md && touch added && ln -s shop ../way`);
  const before = async (name: string) => (await at.files.before(`${at.home}/shop/${name}`)).text;
  expect(await before('src/a.ts')).toBe('one\n');
  expect(await before('deep/er x/new\nline')).toBe('ü\n');
  expect(await before('b.md')).toBe('two\n');
  expect(await before('none')).toBe('');
  // As it lies there: else each of its lines would be another one.
  expect(await before('w.bat')).toBe('a\r\nb\r\n');
  // The page shows what a link leads to.
  expect(await before('link')).toBe('one\n');
  expect(await before('inner/i')).toBe('in\n');
  expect((await at.files.before(`${at.home}/way/src/a.ts`)).text).toBe('one\n');
  for (const name of ['c.md', 'added', 'src', 'inner', 'no/such/file']) {
    expect(await before(name)).toBeNull();
  }
  expect((await at.files.before(`${at.home}/plain.txt`)).text).toBeNull();
  await at.sshd.shell('git init -q fresh && touch fresh/a');
  expect((await at.files.before(`${at.home}/fresh/a`)).text).toBeNull();
  expect(await code(before('nul'))).toBe('not_text');
  expect(await code(before('large'))).toBe('too_big');
  expect(await code(at.files.before('src/a.ts'))).toBe('invalid');
});

test('back as the last commit has it, alone, when it is as somebody has seen it', async () => {
  await using at = await start(`${REPO}
    mkdir -p gone/deep taken && touch gone/deep/f '*.ts' blocked taken/f && git add . && git commit -qm two
    printf 'mine\\n' >src/a.ts && printf 'mine\\n' >b.md && git add b.md && rm -r gone taken blocked
    printf 'mine\\n' >'*.ts' && mkdir blocked && touch blocked/new taken new && ln -s src/a.ts link`);
  const path = (name: string) => `${at.home}/shop/${name}`;
  const back = (name: string, seen: string | number | null) =>
    code(at.files.restore(path(name), seen));
  const all = () =>
    at.sshd.shell('cd shop && tail -n +1 src/a.ts b.md \\*.ts; git status -s; ls -R');
  const stamp = async (name: string) => (await at.files.read(path(name))).stamp;
  const before = await all();
  for (const none of ['new', 'none', 'src', '']) expect(await back(none, null)).toBe('not_found');
  // A folder has its name now, and a file that of its folder.
  expect(await back('blocked', null)).toBe('changed');
  expect(await back('taken/f', null)).toBe('exists');
  // It is there, or it is not; and what was seen of it is not what is there.
  const { files } = await at.files.changed(path(''));
  const time = files.find(({ name }) => name === 'src/a.ts')?.at ?? 0;
  for (const wrong of [null, time - 1, time + 1, 0, '0'.repeat(64), await stamp('new')]) {
    expect(await back('src/a.ts', wrong)).toBe('changed');
  }
  for (const wrong of [time, await stamp('src/a.ts')]) {
    expect(await back('gone/deep/f', wrong)).toBe('changed');
    expect(await back('blocked', wrong)).toBe('changed');
  }
  expect(await all()).toBe(before);

  expect(await back('*.ts', await stamp('*.ts'))).toBe('it worked');
  expect(await at.sshd.shell('cat shop/src/a.ts')).toBe('mine\n');
  expect(await back('b.md', await stamp('b.md'))).toBe('it worked');
  expect(await back('gone/deep/f', null)).toBe('it worked');
  await at.sshd.shell('touch shop/.git/index.lock');
  expect(await back('src/a.ts', time)).toBe('busy');
  await at.sshd.shell('rm shop/.git/index.lock');
  // The text that was seen by a link is that of the file it leads to.
  expect(await back('link', await stamp('link'))).toBe('it worked');
  expect((await at.files.changed(path(''))).files.map(said)).toEqual([
    'gone blocked +0 -0',
    'gone taken/f +0 -0',
    'new blocked/new +0 -0',
    'new link',
    'new new +0 -0',
    'new taken +0 -0',
  ]);
});

test('one that git was told to forget, and ignores, is still there and is not written over', async () => {
  await using at =
    await start(`${REPO} printf 'KEY=example\\n' >.env && git add . && git commit -qm two
    git rm -q --cached .env && printf '.env\\n' >.gitignore && printf 'KEY=real\\n' >.env
    git mv old.txt newer.txt && rm newer.txt && printf 'old.txt\\n' >>.gitignore && echo mine >old.txt`);
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.map(said).toSorted()).toEqual([
    'changed .env',
    'changed old.txt',
    'new .gitignore +2 -0',
  ]);
  for (const name of ['.env', 'old.txt']) {
    expect(files.find((file) => file.name === name)?.at).toBeGreaterThan(1.7e12);
    expect(await code(at.files.restore(`${at.home}/shop/${name}`, null))).toBe('changed');
  }
  expect(await at.sshd.shell('cat shop/.env shop/old.txt')).toBe('KEY=real\nmine\n');
});

test('one that is gone comes back only over nothing: no new file, and no text that git holds', async () => {
  await using at =
    await start(`${REPO} touch x.sh && ln -s b.md link && git add . && git commit -qm two
    printf 'staged\\n' >src/a.ts && git add src/a.ts && rm src/a.ts
    chmod +x x.sh && git add x.sh && rm x.sh && rm b.md link && git rm -q old.txt`);
  const back = (name: string) =>
    at.files.restore(`${at.home}/shop/${name}`, null).then(() => null, problemIn);
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.every(({ state }) => state === 'gone')).toBe(true);
  // Its text is in git's list and in no commit: after this it would be nowhere.
  for (const name of ['src/a.ts', 'x.sh']) {
    expect(files.find((file) => file.name === name)?.isStagedApart).toBe(true);
    expect(await back(name)).toMatchObject({
      code: 'changed',
      message: expect.stringContaining('git holds'),
    });
  }
  expect(await at.sshd.shell('git -C shop show :src/a.ts')).toBe('staged\n');
  // Written anew between the look and the press, even where that leads nowhere.
  await at.sshd.shell("printf 'an hour of work\\n' >shop/b.md && ln -s nowhere shop/link");
  for (const name of ['b.md', 'link']) expect(await back(name)).toMatchObject({ code: 'changed' });
  expect(await at.sshd.shell('cat shop/b.md; readlink shop/link')).toBe(
    'an hour of work\nnowhere\n',
  );
  await at.sshd.shell('rm shop/b.md shop/link');
  for (const name of ['b.md', 'link', 'old.txt']) expect(await back(name)).toBeNull();
  expect(await at.sshd.shell('cat shop/b.md; readlink shop/link; cat shop/old.txt')).toBe(
    'two\nb.md\nx',
  );
});

/** A git that is slower than somebody else: what it is asked to write is there before it does. */
const SLOW_GIT = `#!/bin/bash
[[ ! -e ~/faster || ! " $* " =~ ' '(checkout-index|restore)' ' ]] || echo work >"\${@: -1}"
exec /usr/bin/git "$@"
`;

test('nor over one that is written while it is brought back, and git keeps its list', async () => {
  await using at = await start(`${REPO} git rm -q old.txt && rm b.md && touch ~/faster`);
  await at.sshd.write('bin/git', SLOW_GIT, 0o755);
  const back = (name: string) => code(at.files.restore(`${at.home}/shop/${name}`, null));
  const list = () => at.sshd.shell('git -C shop ls-files -s');
  const before = await list();
  for (const name of ['b.md', 'old.txt']) {
    expect(await back(name)).toBe('changed');
    expect(await at.sshd.shell(`cat shop/${name}`)).toBe('work\n');
  }
  expect(await list()).toBe(before);
  await at.sshd.shell('rm faster shop/b.md shop/old.txt');
  for (const name of ['b.md', 'old.txt']) expect(await back(name)).toBe('it worked');
  expect(await at.files.changed(`${at.home}/shop`)).toMatchObject(NONE);
});

test('while another git writes its list nothing comes back, and then all of it can', async () => {
  await using at = await start(`${REPO} git rm -q old.txt && rm b.md && touch .git/index.lock`);
  const back = (name: string) => code(at.files.restore(`${at.home}/shop/${name}`, null));
  const all = () => at.sshd.shell('cd shop; git ls-files -s; ls -A . .git');
  const before = await all();
  for (const name of ['old.txt', 'b.md']) expect(await back(name)).toBe('busy');
  expect(await all()).toBe(before);
  // Not theirs to take away either: that git is still at it.
  await at.sshd.shell('rm shop/.git/index.lock');
  for (const name of ['old.txt', 'b.md']) expect(await back(name)).toBe('it worked');
  expect(await at.files.changed(`${at.home}/shop`)).toMatchObject(NONE);
});

/** Another git is there for the next list in the moment in which this one has its place. */
const NEXT_GIT = `#!/bin/bash
/usr/bin/mv "$@" && [[ $1 == -f ]] && echo theirs >"\${@: -1}.lock"
`;

test('the lock of a git that comes right after it stays', async () => {
  await using at = await start(`${REPO} rm b.md`);
  await at.sshd.write('bin/mv', NEXT_GIT, 0o755);
  await at.files.restore(`${at.home}/shop/b.md`, null);
  expect(await at.sshd.shell('cat shop/b.md shop/.git/index.lock')).toBe('two\ntheirs\n');
});

test('where git has lost its list a file comes back all the same', async () => {
  await using at = await start(`${REPO} rm b.md .git/index`);
  await at.files.restore(`${at.home}/shop/b.md`, null);
  expect(await at.sshd.shell('cat shop/b.md; git -C shop ls-files; ls shop/.git/index.lock')).toBe(
    'two\nb.md\n',
  );
});

test('what was changed in the second git wrote its list is still told after it', async () => {
  // git goes by the size and the time of a file, and looks into those that are as new as its list. The
  // time a file was last touched at all would tell as well, but nobody can set that one here.
  const second = "touch -d '2026-01-02 03:04:05 UTC'";
  await using at = await start(`${REPO} git config core.trustctime false && ${second} b.md
    git update-index -q --refresh; printf 'owt\\n' >b.md
    ${second} b.md .git/index && rm old.txt`);
  const names = async () => (await at.files.changed(`${at.home}/shop`)).files.map(said);
  expect((await names()).toSorted()).toEqual(['changed b.md +1 -1', 'gone old.txt +0 -1']);
  expect(await code(at.files.restore(`${at.home}/shop/old.txt`, null))).toBe('it worked');
  expect(await names()).toEqual(['changed b.md +1 -1']);
});

test('it comes back as a checkout writes it, and leaves nothing of the way there', async () => {
  await using at =
    await start(`${REPO} mkdir win && printf '*.bat text eol=crlf\\n' >win/.gitattributes
    printf 'a\\nb\\n' >win/w.bat && echo run >x.sh && chmod +x x.sh && git add . && git commit -qm two
    rm -r win x.sh && git rm -q --cached x.sh`);
  const before = await at.sshd.shell('ls -A shop/.git');
  for (const name of ['win/w.bat', 'x.sh']) {
    expect(await code(at.files.restore(`${at.home}/shop/${name}`, null))).toBe('it worked');
  }
  expect(await at.sshd.shell('cat shop/win/w.bat; test -x shop/x.sh && ls -A shop/.git')).toBe(
    `a\r\nb\r\n${before}`,
  );
  const { files } = await at.files.changed(`${at.home}/shop`);
  expect(files.map(said)).toEqual(['gone win/.gitattributes +0 -1']);
});

test('a text that is staged and nowhere else goes only when the person was told', async () => {
  await using at = await start(`${REPO} touch gone && git add gone && git commit -qm two
    git mv old.txt moved.txt && echo more >>moved.txt
    for each in src/a.ts b.md gone new; do echo staged >$each; done
    git add src/a.ts b.md gone new && echo later >src/a.ts && echo later >new && rm gone`);
  const all = () => at.sshd.shell('git -C shop ls-files -s; cat shop/src/a.ts');
  const look = async () => (await at.files.changed(`${at.home}/shop`)).files;
  const files = await look();
  // One that is staged as it is in the folder is not apart, and a new name for a text is no text.
  expect(files.filter((file) => file.isStagedApart).map(({ name }) => name)).toEqual([
    'gone',
    'new',
    'src/a.ts',
  ]);
  const path = `${at.home}/shop/src/a.ts`;
  const back = (name: string, isTold?: boolean) => {
    const seen = files.find((file) => file.name === name)?.at ?? null;
    return at.files.restore(`${at.home}/shop/${name}`, seen, isTold).then(() => null, problemIn);
  };
  const before = await all();
  const { stamp } = await at.files.read(path);
  for (const refused of [
    await back('src/a.ts'),
    await back('src/a.ts', false),
    await back('gone'),
    await at.files.restore(path, stamp).then(() => null, problemIn),
  ]) {
    expect(refused).toMatchObject({
      code: 'changed',
      message: expect.stringContaining('git holds'),
    });
  }
  // Told of what is staged, and what is in the folder is another text by now.
  expect(await code(at.files.restore(path, '0'.repeat(64), true))).toBe('changed');
  expect(await all()).toBe(before);
  expect(await back('b.md')).toBeNull();
  for (const name of ['src/a.ts', 'gone']) expect(await back(name, true)).toBeNull();
  expect((await look()).map(({ name }) => name).toSorted()).toEqual(['moved.txt', 'new']);
});

test('one that two branches changed goes back to ours, and not while nobody has seen it', async () => {
  await using at = await start(`${REPO}
    git checkout -qb other && printf 'theirs\\n' >src/a.ts && git commit -qam two
    git checkout -q main && printf 'ours\\n' >src/a.ts && git commit -qam three
    git merge -q other >/dev/null 2>&1`);
  const path = `${at.home}/shop/src/a.ts`;
  const [file] = (await at.files.changed(`${at.home}/shop`)).files;
  expect(file?.isConflict).toBe(true);
  expect((await at.files.before(path)).text).toBe('ours\n');
  await at.sshd.shell('mv shop/src/a.ts aside');
  expect(await code(at.files.restore(path, null))).toBe('changed');
  expect((await at.files.changed(`${at.home}/shop`)).files[0]?.isStagedApart).toBe(true);
  await at.sshd.shell('mv aside shop/src/a.ts');
  await at.files.restore(path, file?.at ?? null);
  expect(await at.files.changed(`${at.home}/shop`)).toMatchObject(NONE);
});
