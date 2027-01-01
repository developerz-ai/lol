// Files and folders made, moved and deleted on a real server: never over something that is there, and
// nothing goes that is more than a person means.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { readdir } from 'node:fs/promises';
import { problemIn } from '../problem';
import { editOf } from './edit';
import type { Files } from './files';
import script from './scripts/edit.sh' with { type: 'text' };
import { code, REPO, startFiles, startScript } from './testing/files';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const start = async (setup: string) => {
  const at = await startFiles(`${setup}\n`);
  return {
    ...at,
    /** All there is, with what is in it. */
    all: (dir = '.') =>
      at.sshd.shell(
        `cd ${dir} && find . -name bin -prune -o -printf '%y %P %l\\n' | sort; grep -rs . x`,
      ),
  };
};
const isRoot = process.getuid?.() === 0;

test('a new file or folder, with the folders on the way, and never over another one', async () => {
  await using at = await start(`mkdir x && cd x && echo old >file && mkdir dir && ln -s nowhere dead
    mkfifo pipe && mkdir locked && chmod 555 locked`);
  const make = (name: string, kind: 'file' | 'dir' = 'file') =>
    code(at.files.make(`${at.home}/x/${name}`, kind));
  const before = await at.all();
  for (const kind of ['file', 'dir'] as const) {
    for (const taken of ['file', 'dir', 'dead', 'pipe', 'file/in', 'file/in/it', 'dead/in']) {
      expect(await make(taken, kind)).toBe('exists');
    }
    if (!isRoot) expect(await make('locked/in', kind)).toBe('not_allowed');
    expect(await make('n'.repeat(300), kind)).toBe('invalid');
    for (const none of ['a/..', 'a/.', 'a/', '', 'up/../other', './a'])
      expect(await make(none, kind)).toBe('invalid');
  }
  expect(await at.all()).toBe(before);
  expect(await make("a b/$(id)/it's\nnew")).toBe('it worked');
  expect(await make('-rf', 'dir')).toBe('it worked');
  const made = `cd x && [[ -d -rf && ! -e other && ! -e up && -f a\\ b/'$(id)'/it\\'s$'\\n'new ]]`;
  expect(await at.sshd.shell(`${made} && echo yes`)).toBe('yes\n');
});

/** What a browser sends of a file, in two parts. */
const sent = (text: string, size = text.length) => {
  const bytes = new TextEncoder().encode(text);
  const body = new ReadableStream<Uint8Array>({
    start(controller) {
      controller.enqueue(bytes.slice(0, 2));
      controller.enqueue(bytes.slice(2));
      controller.close();
    },
  });
  return [body, size] as const;
};

/** A file as it is now, as a page asks for it before somebody says that it may go. */
const seen = async (files: Files, path: string) =>
  (await files.bytes(path, { at: 0, length: 0 })).stamp;
const SOME = '1-1-1.000000000-1.000000000';

test('a file from elsewhere is whole or not there, and takes the place of another only when told to', async () => {
  await using at = await start(`mkdir x && cd x && echo old >file && chmod 750 file && mkdir dir
    echo far >far && ln -s far link && ln -s nowhere dead && mkfifo pipe && git init -q repo
    ln -s repo/.git/config config && echo one >one && ln one two
    mkdir locked && chmod 555 locked && echo mine >shut && chmod 444 shut`);
  const pathOf = (name: string) => `${at.home}/x/${name}`;
  const put = (name: string, over?: string, text = 'new text') =>
    code(at.files.put(pathOf(name), ...sent(text), over));
  const over = async (name: string, text?: string) =>
    put(name, await seen(at.files, pathOf(name)), text);
  const before = await at.all();
  for (const taken of ['file', 'dir', 'link', 'dead', 'pipe', 'file/in'])
    expect([taken, await put(taken)]).toEqual([taken, 'exists']);
  // A folder, a pipe and what leads nowhere are no files that another could be.
  for (const taken of ['dir', 'dead', 'pipe', 'file/in'])
    expect([taken, await put(taken, SOME)]).toEqual([taken, 'exists']);
  for (const none of ['a/..', 'a/', '', 'up/../other']) {
    expect(await put(none)).toBe('invalid');
    expect(await put(none, SOME)).toBe('invalid');
  }
  for (const none of ['', '1', 'over', `${SOME} `]) expect(await put('file', none)).toBe('invalid');
  // What git keeps for itself, also by a link that leads there.
  expect(await put('repo/.git/hooks/post-commit')).toBe('not_allowed');
  for (const own of ['repo/.git/config', 'config']) expect(await over(own)).toBe('not_allowed');
  // To write into it is the only way for both its names, and that can end in the middle.
  expect(await over('two')).toBe('not_allowed');
  if (!isRoot) {
    expect(await put('locked/in')).toBe('not_allowed');
    expect(await over('shut')).toBe('not_allowed');
  }
  // Cut off on its way, with what was there still there.
  expect(await code(at.files.put(pathOf('cut'), ...sent('half', 9)))).toBe('box_failed');
  const cut = at.files.put(
    pathOf('file'),
    ...sent('half', 9),
    await seen(at.files, pathOf('file')),
  );
  expect(await code(cut)).toBe('box_failed');
  expect(await at.all()).toBe(before);

  const { path } = await at.files.put(pathOf(`a b/$(id)/it's.ts`), ...sent('new text'));
  expect(path).toBe(pathOf(`a b/$(id)/it's.ts`));
  expect(await over('file')).toBe('it worked');
  expect(await over('link', 'through')).toBe('it worked');
  const says = await at.sshd.shell(`cd x && new=$(find . -name "it's.ts") && cat "$new" && echo &&
    touch plain && [[ $(stat -c %a "$new") == $(stat -c %a plain) ]] && rm plain &&
    stat -c %a file && cat file && echo && cat far && echo && readlink link && ls -A`);
  expect(says.split('\n')).toEqual([
    ...['new text', '750', 'new text', 'through', 'far'],
    ...['a b', 'config', 'dead', 'dir', 'far', 'file', 'link', 'locked', 'one', 'pipe', 'repo'],
    ...['shut', 'two', ''],
  ]);
});

test('what was written since somebody said that it may go stays', async () => {
  await using at = await start(
    'mkdir x && cd x && echo old >file && echo far >far && ln -s far link',
  );
  for (const name of ['file', 'link']) {
    const path = `${at.home}/x/${name}`;
    const was = await seen(at.files, path);
    await at.sshd.shell(`echo work >x/${name}`);
    const asked = at.files.put(path, ...sent('new text'), was);
    await expect(asked).rejects.toThrow('It is not what you saw any more');
    expect(await code(at.files.put(path, ...sent('new text'), was))).toBe('changed');
    expect(await at.sshd.shell(`cat x/${name}; ls -A x | wc -l`)).toBe('work\n3\n');
  }
  // Gone since: nothing is lost by it.
  const was = await seen(at.files, `${at.home}/x/file`);
  await at.sshd.shell('rm x/file');
  expect(await code(at.files.put(`${at.home}/x/file`, ...sent('new text'), was))).toBe('it worked');
});

/** The script alone, over `file`, with another program in front of a real one. */
const over = async (program: string, does: string) => {
  const at = await startScript(
    script,
    `printf '#!/bin/sh\\n${does}\\n' >bin/${program} && chmod 755 bin/${program} && echo mine >file && chmod 640 file`,
  );
  const was = (await Bun.$`stat -c %d-%i-%.9Y-%.9Z ${at.dir}/file`.text()).trim();
  const { code: ended, out } = await at.run(['put', `${at.dir}/file`, '3', was], 'new');
  const now = await Bun.file(`${at.dir}/file`).text();
  const all = (await readdir(at.dir)).toSorted();
  await at[Symbol.asyncDispose]();
  return { ended, out, now, all };
};

test('what is written while the other one is on its way stays as well, and nothing is left of that', async () => {
  // As the bytes come in, after the look at the file that is made first.
  expect(await over('head', 'echo more >>file; exec /usr/bin/head "$@"')).toEqual({
    ...{ ended: 17, out: 'seen', now: 'mine\nmore\n', all: ['bin', 'file'] },
  });
});

test('one whose owner would be another is not replaced, though cp says that all went well', async () => {
  expect(await over('cp', 'exit 0')).toEqual({
    ...{ ended: 13, out: 'owner', now: 'mine\n', all: ['bin', 'file'] },
  });
});

test('a file that is on its way for minutes takes no turn of what is read meanwhile', async () => {
  const asked: string[] = [];
  const told = (who: string) => ({
    run: async () => {
      asked.push(who);
      return { code: 0, out: '/w/a', err: '' };
    },
  });
  const edit = editOf(told('a turn') as never, told('the line') as never);
  await edit.put('/w/a', ...sent('ab'));
  await edit.make('/w/b', 'file');
  expect(asked).toEqual(['the line', 'a turn']);
});

test('of many who want one name at the same time one gets it', async () => {
  await using at = await start(
    'mkdir x && cd x && touch from-1 from-2 from-3 && mkdir from-4 && touch from-4/in',
  );
  const dir = `${at.home}/x`;
  for (const kind of ['file', 'dir'] as const) {
    const all = Array.from({ length: 6 }, () => code(at.files.make(`${dir}/one-${kind}`, kind)));
    const ends = await Promise.all(all);
    expect(ends.toSorted()).toEqual([...Array(5).fill('exists'), 'it worked']);
  }
  const puts = Array.from({ length: 6 }, () => code(at.files.put(`${dir}/put`, ...sent('it'))));
  expect((await Promise.all(puts)).toSorted()).toEqual([...Array(5).fill('exists'), 'it worked']);
  const moves = [1, 2, 3, 4].map((n) => code(at.files.move(`${dir}/from-${n}`, `${dir}/to`)));
  expect((await Promise.all(moves)).toSorted()).toEqual([...Array(3).fill('exists'), 'it worked']);
  // The others are where they were.
  expect(await at.sshd.shell('cd x && ls -d from-* to | wc -l')).toBe('4\n');
});

test('when somebody takes the name in the last moment it is theirs, whatever this mv says of it', async () => {
  // Another one writes it after the look and before the move; an old `mv -n` says nothing.
  await using at = await startScript(
    script,
    `printf '#!/bin/sh\\necho theirs >to\\nexit 0\\n' >bin/mv && chmod 755 bin/mv && echo mine >from`,
  );
  expect((await at.run(['move', `${at.dir}/from`, `${at.dir}/to`])).code).toBe(12);
  expect(await Bun.file(`${at.dir}/to`).text()).toBe('theirs\n');
  expect(await Bun.file(`${at.dir}/from`).text()).toBe('mine\n');
});

test('another name, another folder, or both; a link goes as the link it is', async () => {
  await using at =
    await start(`mkdir -p x/dir/in y && cd x && echo a >a && echo b >b && touch dir/in/f
    ln -s dir link && ln -s x ../way && ln -s ../b 'dir/to b'`);
  const { home, files } = at;
  const move = (from: string, to: string) => code(files.move(`${home}/${from}`, `${home}/${to}`));
  const before = await at.all();
  expect(await move('x/a', 'x/b')).toBe('exists');
  expect(await move('x/a', 'x/a')).toBe('exists');
  expect(await move('x/a', 'x/dir')).toBe('exists');
  expect(await move('x/a', 'x/b/c')).toBe('exists');
  expect(await move('x/none', 'x/c')).toBe('not_found');
  expect(await move('x/b/none', 'x/c')).toBe('not_found');
  for (const into of ['x/dir/new', 'x/dir/in/deep/new', 'way/dir/new', 'x/link/new']) {
    expect(await move('x/dir', into)).toBe('not_allowed');
  }
  expect(await at.all()).toBe(before);
  expect(await move('x/a', "y/new\nfolder/it's a")).toBe('it worked');
  expect(await move('x/link', 'x/dir/link')).toBe('it worked');
  expect(await move('way/dir', 'y/dir 2')).toBe('it worked');
  expect(await move('y/dir 2/', 'y/dir 23')).toBe('it worked');
  expect(await at.sshd.shell('cat y/new*/*; readlink "y/dir 23/link" "y/dir 23/to b"; ls x')).toBe(
    'a\ndir\n../b\nb\n',
  );
});

test('a file and a folder go for good, and of a link the link alone', async () => {
  await using at =
    await start(`mkdir -p x/full/deep keep && touch keep/f x/full/deep/f x/-rf 'x/a b'
    ln -s ../keep x/link && ln -s ../../keep x/full/link && ln -s nowhere x/dead && ln -s x way`);
  const gone = (name: string, kind: 'file' | 'dir' = 'file') =>
    code(at.files.delete(`${at.home}/${name}`, kind));
  expect(await gone('x/none')).toBe('not_found');
  expect(await gone('x/a b/none')).toBe('not_found');
  // As the tree has them: a link to a folder is a folder there.
  for (const name of ['x/link', 'x/full']) expect(await gone(name, 'dir')).toBe('it worked');
  for (const name of ['x/-rf', 'x/a b', 'way/dead']) expect(await gone(name)).toBe('it worked');
  expect(await at.sshd.shell('ls -A x keep')).toBe('keep:\nf\n\nx:\n');
  expect(await gone('way/', 'dir')).toBe('it worked');
  expect(await at.sshd.shell('ls -d x')).toBe('x\n');
});

test('what became something else since somebody was asked about it stays', async () => {
  await using at =
    await start(`mkdir -p x/out x/way && cd x && touch out/work was && ln -s out to-dir
    ln -s was to-file && rmdir way && touch way`);
  const before = await at.all();
  for (const [name, kind] of [
    // A file when it was asked about, a folder with work in it now; and the reverse.
    ...([
      ['out', 'file'],
      ['way', 'dir'],
    ] as const),
    ...([
      ['to-dir', 'file'],
      ['to-file', 'dir'],
    ] as const),
  ] as const) {
    const why = await at.files.delete(`${at.home}/x/${name}`, kind).then(() => null, problemIn);
    expect(why).toMatchObject({ code: 'changed', fix: 'Look at it again.' });
  }
  expect(await at.all()).toBe(before);
});

test('a file that was written again since git listed it stays, to the millisecond', async () => {
  await using at = await start(`mkdir x && cd x && touch -d '2026-01-02 03:04:05.678 UTC' a b
    ln -s a link && touch -h -d '2026-01-02 03:04:05.008 UTC' link`);
  const written = Date.UTC(2026, 0, 2, 3, 4, 5, 678);
  const gone = (name: string, seen: number) =>
    at.files.delete(`${at.home}/x/${name}`, 'file', seen);
  for (const other of [0, written - 1, written + 1]) {
    expect(await gone('a', other).then(() => null, problemIn)).toMatchObject({
      code: 'changed',
      message: expect.stringContaining('not what you saw'),
    });
  }
  expect(await at.sshd.shell('ls x')).toBe('a\nb\nlink\n');
  await gone('a', written);
  // Of a link it is the link's own, as git has it.
  expect(await code(gone('link', written))).toBe('changed');
  await gone('link', written - 670);
  expect(await at.sshd.shell('ls x')).toBe('b\n');
});

test('above a link is another folder than its letters say, so no such path is taken', async () => {
  await using at = await start(`mkdir -p x a/deep && printf mine >x/note && printf other >a/note
    ln -s ../a/deep x/link`);
  const before = await at.all();
  const [note, fresh] = [`${at.home}/x/link/../note`, `${at.home}/x/link/../new`];
  for (const asked of [
    at.files.delete(note, 'file'),
    at.files.move(note, `${at.home}/x/new`),
    at.files.move(`${at.home}/x/note`, fresh),
    at.files.make(fresh, 'file'),
    at.files.restore(note, null),
  ]) {
    expect(await code(asked)).toBe('invalid');
  }
  expect(await at.all()).toBe(before);
});

/** With an `rm` and an `mv` that only note what they were asked: whatever is wrong with a refusal,
 *  nothing of the machine the tests run on goes. */
const harmless = async (setup: string) => {
  const at = await start(`for name in rm mv; do
      printf '#!/bin/sh\\necho "$0 $*" >>"$HOME/asked"\\n' >bin/$name && chmod 755 bin/$name
    done; ${setup}`);
  const found = await at.sshd.shell('command -v rm mv');
  if (found !== `${at.home}/bin/rm\n${at.home}/bin/mv\n`)
    throw new TypeError('the real rm is there');
  return at;
};

test('what is more than one thing in a tree is never deleted and never moved', async () => {
  await using at = await harmless(`mkdir -p workspace/acme/empty 'plain/in' disk/acme && (${REPO})
    git init -q --bare plain/bare && mkdir tree && echo 'gitdir: ../shop' >tree/.git
    git init -q --bare keep/remotes/shop.git && mkdir -p docs/in && touch docs/in/HEAD
    mkdir -p many/deep held/tree && git init -q many/deep/repo && echo 'gitdir: ../../shop' >held/tree/.git
    ln -s shop/.git/hooks hooks && ln -s . me`);
  const { home, files } = at;
  const above = home.slice(0, home.lastIndexOf('/'));
  const whole = [
    ...['/', '//', above, '/tmp', home, `${home}/`],
    ...['workspace', 'workspace/acme', 'me/workspace', 'shop', 'tree', 'plain/bare'].map(
      (name) => `${home}/${name}`,
    ),
    ...['shop/.git', 'shop/.git/config', 'shop/.git/refs', 'hooks/new'].map(
      (name) => `${home}/${name}`,
    ),
  ];
  await at.sshd.shell('touch shop/.git/hooks/new');
  for (const path of whole) {
    expect([path, await code(files.delete(path, 'dir'))]).toEqual([path, 'not_allowed']);
    expect([path, await code(files.move(path, `${home}/plain/new`))]).toEqual([
      path,
      'not_allowed',
    ]);
  }
  // A repository somewhere in it goes with the folder, but is still there after a move.
  expect(await code(files.delete(`${home}/many`, 'dir'))).toBe('not_allowed');
  // So does a worktree, with what nobody has committed in it.
  expect(await code(files.delete(`${home}/held`, 'dir'))).toBe('not_allowed');
  // And one that is only pushed to: the work of many can be in it.
  expect(await code(files.delete(`${home}/keep`, 'dir'))).toBe('not_allowed');
  expect(await code(files.move(`${home}/plain/in`, `${home}/shop/.git/in`))).toBe('not_allowed');
  expect(await at.sshd.read('asked')).toBeNull();
  // And what is not one of these is asked for.
  for (const name of ['workspace/acme/empty', 'docs']) {
    await files.delete(`${home}/${name}`, 'dir').catch(() => undefined);
  }
  expect(await at.sshd.read('asked')).toBe(
    ['workspace/acme/empty', 'docs']
      .map((name) => `${home}/bin/rm -rf --one-file-system -- ${home}/${name}\n`)
      .join(''),
  );
  const why = await files
    .delete(`${home}/shop`, 'dir')
    .catch((thrown: unknown) => problemIn(thrown));
  expect(why).toEqual({
    code: 'not_allowed',
    message: 'That is a whole repository, with all of its history.',
    fix: 'Do that in a terminal there.',
  });
});

test('where the workspace is a link to another place, that is as safe', async () => {
  await using at = await harmless('mkdir -p disk/acme/shop && ln -s disk workspace');
  for (const path of ['workspace', 'disk', 'disk/acme', 'workspace/acme']) {
    expect(await code(at.files.delete(`${at.home}/${path}`, 'dir'))).toBe('not_allowed');
  }
  expect(await at.sshd.read('asked')).toBeNull();
});

test('a disk that is mounted there, or somewhere in it, stays', async () => {
  await using at = await startScript(
    script.replaceAll('/proc/self/mountinfo', '"$HOME/mounts"'),
    `printf '#!/bin/sh\\necho "$0" >>asked\\n' >bin/rm && cp bin/rm bin/mv && chmod 755 bin/*
    mkdir -p 'a/my disk/in' b abc && printf '%s\\n' "22 1 8:1 / / rw - ext4 x rw" \\
      "23 22 8:2 / $PWD/a/my\\\\040disk rw - ext4 y rw" >mounts`,
  );
  for (const path of ['a', 'a/my disk']) {
    for (const args of [
      ['delete', 'dir', `${at.dir}/${path}`],
      ['move', `${at.dir}/${path}`, `${at.dir}/new`],
    ]) {
      const run = at.run(args);
      expect(await run).toMatchObject({ code: 13, out: 'mount' });
    }
  }
  expect(await Bun.file(`${at.dir}/asked`).exists()).toBe(false);
  await at.run(['delete', 'dir', `${at.dir}/b`]);
  expect(await Bun.file(`${at.dir}/asked`).exists()).toBe(true);
});

test('from one disk to another nothing is moved', async () => {
  // Beside `from` it says that it is on another one.
  await using at = await startScript(
    script,
    `printf '#!/bin/sh\\ncase "$*" in "-c %%d -- "*) echo 7 ;; *) exec /usr/bin/stat "$@" ;; esac\\n' >bin/stat
    chmod 755 bin/stat && touch from`,
  );
  const ran = await at.run(['move', `${at.dir}/from`, `${at.dir}/new/to`]);
  expect(ran).toMatchObject({ code: 13, out: 'disk' });
  expect(await Bun.file(`${at.dir}/from`).exists()).toBe(true);
});

test('what may not be deleted is said, also when the rest of the folder is gone', async () => {
  if (isRoot) return;
  await using at =
    await start(`mkdir -p x/some/shut && touch x/some/a x/some/shut/b && chmod 555 x/some/shut
    mkdir y && touch y/f && chmod 555 y`);
  const some = await at.files
    .delete(`${at.home}/x/some`, 'dir')
    .catch((thrown: unknown) => problemIn(thrown));
  expect(some).toMatchObject({
    code: 'not_allowed',
    message: expect.stringContaining('still there'),
  });
  expect(await code(at.files.delete(`${at.home}/y/f`, 'file'))).toBe('not_allowed');
  expect(await at.sshd.shell('chmod -R u+w x y; find x y -type f')).toBe('x/some/shut/b\ny/f\n');
});

test('a full disk is told as one', async () => {
  await using at = await start(`for name in mkdir mv; do
    printf '#!/bin/sh\\necho "$0: No space left on device" >&2; exit 1\\n' >bin/$name; chmod 755 bin/$name
  done; echo a >a`);
  expect(await code(at.files.make(`${at.home}/new/f`, 'file'))).toBe('disk_full');
  expect(await code(at.files.move(`${at.home}/a`, `${at.home}/b`))).toBe('disk_full');
  expect(await at.sshd.read('a')).toBe('a\n');
});
