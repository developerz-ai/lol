import { afterAll, afterEach, beforeAll, beforeEach, describe, expect, test } from 'bun:test';
import {
  copyFileSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  rmSync,
  symlinkSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, join } from 'node:path';
import {
  builds,
  bunVersion,
  ccache,
  doctor,
  github,
  linters,
  type Roots,
  testDir,
  tidyCache,
  web,
} from './doctor';
import { BUILD_LOCK, TREE_USED } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { fakeRunner } from './lib/fake-runner';
import { scratchDir, testDirs, vcpkgTrees } from './lib/leftovers';
import { tryLock } from './lib/lock';
import { PINNED_TOOLS } from './lib/pinned-tools';
import { type Report, report } from './lib/report';
import { shq } from './lib/terminal';
import { TidyCache } from './lib/tidy-cache';

// A throwaway repo with an origin: every worktree state doctor tells apart. gh is absent (its
// auth check fails), so only git decides; HOME and vcpkg point into the temp dir.
const scratch = mkdtempSync(join(tmpdir(), 'lol-doctor-'));
const repo = join(scratch, 'repo');
const origin = join(scratch, 'origin.git');
// --prune deletes below these: never in the box's own directories here.
const roots: Roots = {
  checkout: repo,
  temps: [join(scratch, 'temp')],
  tidyCache: join(scratch, 'tidy'),
  vcpkgTrees: join(scratch, 'trees'),
};
const removing: string[] = [];
const look = (prune: boolean) => doctor(withEnv, roots, prune, (text) => void removing.push(text));
const env = {
  HOME: scratch,
  GIT_CONFIG_NOSYSTEM: '1',
  GIT_AUTHOR_NAME: 't',
  GIT_AUTHOR_EMAIL: 't@example.com',
  GIT_COMMITTER_NAME: 't',
  GIT_COMMITTER_EMAIL: 't@example.com',
};
const answer = (code: number, stderr = '') =>
  Promise.resolve({ code, stdout: '', stderr, timedOut: false, ms: 0 });
// gh is logged out; the compiler probe answers at once (doctor's toolchain check is not the test).
const withEnv: Runner = (argv, options = {}) =>
  argv[0] === 'gh'
    ? answer(1, 'not logged in')
    : argv.includes('-fsyntax-only')
      ? answer(0)
      : run(argv, { ...options, env: { ...env, ...options.env } });
const git = async (cwd: string, ...args: string[]): Promise<void> => {
  const r = await run(['git', ...args], { cwd, env });
  if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
};
const tree = async (name: string, push: boolean): Promise<void> => {
  const dir = join(repo, '.claude/worktrees', name);
  await git(repo, 'worktree', 'add', '-q', '-b', name, dir, 'origin/main');
  writeFileSync(join(dir, `${name}.txt`), name);
  await git(dir, 'add', '-A');
  await git(dir, 'commit', '-qm', name);
  if (push) await git(dir, 'push', '-q', '-u', 'origin', name);
};

let first = '';
let pruned = '';
let offline = '';
const saved = { ...process.env };

beforeAll(async () => {
  process.env['HOME'] = scratch;
  process.env['VCPKG_ROOT'] = join(scratch, 'no-vcpkg');
  delete process.env['XDG_CACHE_HOME'];
  await git(scratch, 'init', '-q', '--bare', origin);
  await git(scratch, 'init', '-q', '-b', 'main', repo);
  for (const f of ['vcpkg.json', 'CMakePresets.json'])
    copyFileSync(join(import.meta.dir, '..', f), join(repo, f));
  writeFileSync(join(repo, '.gitignore'), '/.claude/worktrees/\n/build/\n/tmp/\n.env\n');
  await git(repo, 'add', '-A');
  await git(repo, 'commit', '-qm', 'base');
  await git(repo, 'remote', 'add', 'origin', origin);
  await git(repo, 'push', '-q', '-u', 'origin', 'main');
  await tree('fresh', false); // never pushed: in flight
  await tree('pushed', true); // pushed, still on origin: in flight
  await tree('gone', true); // pushed, then deleted on origin, its commit nowhere else
  await git(repo, 'push', '-q', 'origin', '--delete', 'gone');
  // As if fetched before another checkout deleted it on origin: the tracking ref is still here.
  await git(repo, 'update-ref', 'refs/remotes/origin/gone', 'refs/heads/gone');
  await tree('landed', true); // pushed and merged into main
  await git(repo, 'merge', '-q', '--no-edit', 'landed');
  await git(repo, 'push', '-q', 'origin', 'main');
  await tree('dirty', true); // gone from origin, with uncommitted work
  await git(repo, 'push', '-q', 'origin', '--delete', 'dirty');
  writeFileSync(join(repo, '.claude/worktrees/dirty/wip.txt'), 'wip');
  await tree('secrets', true); // gone from origin, clean, but holds an ignored local .env
  await git(repo, 'push', '-q', 'origin', '--delete', 'secrets');
  writeFileSync(join(repo, '.claude/worktrees/secrets/.env'), 'KEY=local');
  mkdirSync(join(repo, '.claude/worktrees/secrets/build/x'), { recursive: true });
  await tree('notes', true); // gone from origin, clean, but holds ignored notes under tmp/
  await git(repo, 'push', '-q', 'origin', '--delete', 'notes');
  mkdirSync(join(repo, '.claude/worktrees/notes/tmp'), { recursive: true });
  writeFileSync(join(repo, '.claude/worktrees/notes/tmp/notes.txt'), 'mine');
  mkdirSync(join(repo, 'build/oops'), { recursive: true });
  mkdirSync(join(repo, 'Testing/Temporary'), { recursive: true }); // ctest run from the root
  // A detached worktree with a commit only its HEAD holds: work in progress, never stale.
  const detached = join(repo, '.claude/worktrees/detached');
  await git(repo, 'worktree', 'add', '-q', '--detach', detached, 'origin/main');
  writeFileSync(join(detached, 'd.txt'), 'd');
  await git(detached, 'add', '-A');
  await git(detached, 'commit', '-qm', 'detached work');

  // A detached worktree with its own commit whose directory vanished (an unmounted disk).
  const vanished = join(repo, '.claude/worktrees/vanished');
  await git(repo, 'worktree', 'add', '-q', '--detach', vanished, 'origin/main');
  writeFileSync(join(vanished, 'v.txt'), 'v');
  await git(vanished, 'add', '-A');
  await git(vanished, 'commit', '-qm', 'vanished work');
  rmSync(vanished, { recursive: true, force: true });

  const report1 = await look(false);
  first = report1.lines.join('\n');
  expect(report1.fixes).toBeGreaterThan(0);
  pruned = (await look(true)).lines.join('\n');
  await git(repo, 'remote', 'set-url', 'origin', join(scratch, 'nowhere.git'));
  offline = (await look(false)).lines.join('\n');
}, 120_000);

afterAll(() => {
  process.env = saved;
  rmSync(scratch, { recursive: true, force: true });
});

const fixes = (text: string): string =>
  text
    .split('\n')
    .filter((l) => l.includes('FIX'))
    .join('\n');
const oks = (text: string): string =>
  text
    .split('\n')
    .filter((l) => l.includes('  ok '))
    .join('\n');

describe('doctor: findings', () => {
  test('stale worktrees, a stray build dir and a missing vcpkg are FIX lines', () => {
    expect(fixes(first)).toContain('.claude/worktrees/gone');
    expect(first).toContain('landed is merged into origin/main');
    expect(fixes(first)).toContain('.claude/worktrees/dirty');
    expect(first).toContain('build/oops');
    expect(fixes(first)).toContain('Testing at the repo root');
    expect(first).toContain('no vcpkg at');
  });

  test('a fresh or a pushed-and-live worktree is in flight', () => {
    expect(oks(first)).toContain('.claude/worktrees/fresh (');
    expect(oks(first)).toContain('.claude/worktrees/pushed (');
  });

  test('offline, a failed remote listing never makes a live branch look gone', () => {
    expect(offline).toContain('ls-remote origin failed');
    expect(oks(offline)).toContain('.claude/worktrees/pushed (');
  });
});

describe('doctor --prune', () => {
  test('where it deletes is always given: without it, it does not compile', () => {
    // Never called: tsc grades it, for an error that is expected and missing is one too.
    const forgotten = () => [
      // @ts-expect-error no temp dirs
      doctor(run, { checkout: '', tidyCache: '', vcpkgTrees: '' }, true, () => undefined),
      // @ts-expect-error no tidy cache
      doctor(run, { checkout: '', temps: [], vcpkgTrees: '' }, true, () => undefined),
      // @ts-expect-error no vcpkg trees
      doctor(run, { checkout: '', temps: [], tidyCache: '' }, true, () => undefined),
      // @ts-expect-error no checkout
      doctor(run, { temps: [], tidyCache: '', vcpkgTrees: '' }, true, () => undefined),
      // @ts-expect-error no roots at all
      doctor(run),
    ];
    expect(forgotten).toBeFunction();
  });

  test('says what it removes before it does', () => {
    expect(removing.join('\n')).toMatch(
      /^removing \.claude\/worktrees\/landed \(.*, landed is merged/m,
    );
  });

  test('keeps a dirty worktree, and a branch whose commits are nowhere else', async () => {
    expect(pruned).toContain('wip.txt): kept');
    expect(existsSync(join(repo, '.claude/worktrees/dirty'))).toBe(true);
    expect(pruned).toContain('kept branch gone');
    const branches = await run(['git', 'branch', '--list', 'gone', 'landed'], { cwd: repo });
    expect(branches.stdout.trim()).toBe('gone');
  });

  test('an ignored local file (a .env) keeps the worktree; build output does not', () => {
    expect(pruned).toContain('(.env): kept');
    expect(existsSync(join(repo, '.claude/worktrees/secrets/.env'))).toBe(true);
    expect(pruned).toContain('(tmp/notes.txt): kept');
  });

  test('remote-tracking refs are never pruned: they may be the last ref to commits', async () => {
    const refs = await run(['git', 'for-each-ref', '--format=%(refname)', 'refs/remotes/origin/'], {
      cwd: repo,
    });
    expect(refs.stdout).toContain('refs/remotes/origin/gone');
  });

  test("a missing worktree's unreferenced detached HEAD is kept under refs/doctor/ before the prune", async () => {
    const refs = await run(['git', 'for-each-ref', '--format=%(refname)', 'refs/doctor/'], {
      cwd: repo,
    });
    expect(refs.stdout).toContain('refs/doctor/vanished-');
    expect(pruned).toContain('as refs/doctor/vanished-');
    expect(fixes(first)).toContain('directory is missing');
  });

  test('a detached worktree with its own commit is kept', () => {
    expect(oks(first)).toContain('.claude/worktrees/detached (');
    expect(existsSync(join(repo, '.claude/worktrees/detached'))).toBe(true);
  });

  test('removes the clean stale worktrees, never a live one', () => {
    expect(existsSync(join(repo, '.claude/worktrees/gone'))).toBe(false);
    expect(existsSync(join(repo, '.claude/worktrees/landed'))).toBe(false);
    expect(existsSync(join(repo, '.claude/worktrees/fresh'))).toBe(true);
    expect(existsSync(join(repo, '.claude/worktrees/pushed'))).toBe(true);
  });
});

test('shq: a pasted path stays one shell word', () => {
  expect(shq(".claude/worktrees/a b;$(x)'q")).toBe("'.claude/worktrees/a b;$(x)'\\''q'");
});

describe('the linters', () => {
  /** Each tool on PATH reports `version`, or its pinned one. */
  const reporting = (version?: string): Runner =>
    fakeRunner(([tool = '']) => {
      const name = tool.replace('/usr/bin/', '') as keyof typeof PINNED_TOOLS;
      return { stdout: `version ${version ?? PINNED_TOOLS[name]?.version ?? '22.1.0'}\n` };
    }).run;
  const plain = (name: string): string | null => (/-\d+$/.test(name) ? null : `/usr/bin/${name}`);
  const env = { LOL_TOOLS: join(scratch, 'no-tools') };

  test("another version of any is a FIX naming CI's and its line, not ok", async () => {
    const r = report(() => undefined);
    await linters(r, reporting('18.0.0'), plain, env);
    expect(r.fixes).toBe(4);
    const text = r.lines.join('\n');
    expect(text).toContain('sudo apt-get install -y clang-tidy-22');
    for (const [name, { version }] of Object.entries(PINNED_TOOLS))
      expect(text).toContain(`${name} ${version} is what CI grades with`);
  });

  test('the pinned versions are ok', async () => {
    const r = report(() => undefined);
    await linters(r, reporting(), plain, env);
    expect({ fixes: r.fixes, lines: r.lines.length }).toEqual({ fixes: 0, lines: 4 });
  });
});

describe('build dirs', () => {
  test("bench's and the musl build's dirs are known; a stale dependency record is a note", async () => {
    const root = mkdtempSync(join(tmpdir(), 'lol-doctor-builds-'));
    try {
      copyFileSync(
        join(import.meta.dir, '..', 'CMakePresets.json'),
        join(root, 'CMakePresets.json'),
      );
      writeFileSync(join(root, 'vcpkg.json'), '{"name":"lol"}\n');
      for (const d of ['bench', 'dist-linux', 'debug'])
        mkdirSync(join(root, 'build', d), { recursive: true }); // bench/lib.sh compiles, no CMake
      writeFileSync(join(root, 'build/dist-linux/CMakeCache.txt'), '');
      writeFileSync(join(root, 'build/debug/CMakeCache.txt'), '');
      writeFileSync(join(root, 'build/debug/lol-deps.sha256'), 'an older set\n');
      const r = report(() => undefined);
      await builds(r, run, root);
      expect(r.fixes).toBe(0);
      const text = r.lines.join('\n');
      expect(text).toContain('ok    build/bench');
      expect(text).toContain('note  build/debug');
      expect(text).toContain('configured for another dependency set');
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  });
});

test.skipIf(process.getuid?.() === 0)(
  "root's build output is a FIX with the line that removes it",
  async () => {
    const root = mkdtempSync(join(tmpdir(), 'lol-doctor-root-'));
    try {
      copyFileSync(
        join(import.meta.dir, '..', 'CMakePresets.json'),
        join(root, 'CMakePresets.json'),
      );
      writeFileSync(join(root, 'vcpkg.json'), '{"name":"lol"}\n');
      for (const d of ['bench', 'dist-linux'])
        mkdirSync(join(root, 'build', d), { recursive: true });
      // What find prints when one of the files in dist-linux is root's.
      const rootsFile: Runner = async (argv, options) =>
        argv[0] === 'find' && argv[1]?.endsWith('dist-linux')
          ? { ...(await answer(0)), stdout: `${argv[1]}/lol\n` }
          : run(argv, options);
      const r = report(() => undefined);
      await builds(r, rootsFile, root);
      expect(r.fixes).toBe(1);
      expect(r.lines.join('\n')).toMatch(
        /FIX {3}build\/dist-linux .*: sudo rm -rf build\/dist-linux$/m,
      );
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  },
);

describe('a build dir no preset names', () => {
  const DAY = 86_400_000;
  /** A checkout with these build dirs, each last built `days` ago. */
  const checkout = (dirs: Readonly<Record<string, number>>): string => {
    const root = mkdtempSync(join(tmpdir(), 'lol-doctor-seats-'));
    copyFileSync(join(import.meta.dir, '..', 'CMakePresets.json'), join(root, 'CMakePresets.json'));
    writeFileSync(join(root, 'vcpkg.json'), '{"name":"lol"}\n');
    for (const [name, days] of Object.entries(dirs)) {
      const dir = join(root, 'build', name);
      mkdirSync(dir, { recursive: true });
      const at = new Date(Date.now() - days * DAY);
      const files = ['CMakeCache.txt', '.ninja_log', BUILD_LOCK];
      for (const file of files) writeFileSync(join(dir, file), '');
      for (const path of [...files.map((file) => join(dir, file)), dir]) utimesSync(path, at, at);
    }
    return root;
  };
  const check = async (root: string) => {
    const r = report(() => undefined);
    await builds(r, run, root);
    return { text: r.lines.join('\n'), fixes: r.fixes };
  };

  test('one in use is ok; one idle for two days is named with the command that removes it', async () => {
    const root = checkout({ 'debug@busy': 0, 'debug@gone': 3 });
    try {
      const { text, fixes } = await check(root);
      expect(fixes).toBe(1);
      expect(text).toMatch(/ok {4}build\/debug@busy .*a seat's, last used 0 h ago/);
      expect(text).toMatch(/FIX {3}build\/debug@gone .*3 days: rm -rf build\/debug@gone/);
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  });

  test('one that a run holds is in use, however old its files look', async () => {
    const root = checkout({ 'debug@slow': 9 });
    try {
      using lock = tryLock(join(root, 'build/debug@slow', BUILD_LOCK));
      expect(lock).toBeDefined();
      const before = new Date(Date.now() - 9 * DAY);
      utimesSync(join(root, 'build/debug@slow', BUILD_LOCK), before, before);
      const { text, fixes } = await check(root);
      expect(fixes).toBe(0);
      expect(text).toMatch(/ok {4}build\/debug@slow .*in use/);
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  });

  test('one configured by hand and in use is ok: never the line that removes a running build', async () => {
    const root = checkout({ 'ag-busy': 0, 'ag-gone': 3 });
    try {
      for (const name of ['ag-busy', 'ag-gone']) rmSync(join(root, 'build', name, BUILD_LOCK));
      const past = new Date(Date.now() - 3 * DAY); // removing the lock was a change
      utimesSync(join(root, 'build/ag-gone'), past, past);
      const { text, fixes } = await check(root);
      expect(text).toMatch(/ok {4}build\/ag-busy .*last used 0 h ago/);
      expect(text).toMatch(/FIX {3}build\/ag-gone .*rm -rf build\/ag-gone/);
      expect(fixes).toBe(1);
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  });

  test("a directory without our runs' lock, an unknown preset's or a symlink is no seat's", async () => {
    const root = checkout({ 'ag-notes': 9, 'debug@notes': 9, 'other@ui': 9 });
    try {
      const past = new Date(Date.now() - 9 * DAY); // removing the lock is a change
      rmSync(join(root, 'build/debug@notes', BUILD_LOCK));
      utimesSync(join(root, 'build/debug@notes'), past, past);
      symlinkSync(join(root, 'build/other@ui'), join(root, 'build/debug@link'));
      const { text } = await check(root);
      for (const name of ['ag-notes', 'debug@notes', 'other@ui', 'debug@link'])
        expect(text).toMatch(new RegExp(`build/${name} .*is not a preset's build dir`));
    } finally {
      rmSync(root, { recursive: true, force: true });
    }
  });
});

test('a file beside the build dirs (a lock of someone else) is passed over', async () => {
  const root = mkdtempSync(join(tmpdir(), 'lol-doctor-file-'));
  try {
    copyFileSync(join(import.meta.dir, '..', 'CMakePresets.json'), join(root, 'CMakePresets.json'));
    mkdirSync(join(root, 'build'));
    writeFileSync(join(root, 'build/shared.lock'), '');
    const r = report(() => undefined);
    await builds(r, run, root);
    expect(r.lines).toEqual(['builds']);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

describe('what runs leave behind', () => {
  const DAY = 86_400_000;
  let root = '';
  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-doctor-left-'));
    mkdirSync(join(root, 'bin'));
    for (const name of ['check', 'soak', 'test']) writeFileSync(join(root, 'bin', name), '');
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));
  /** A file at `path`, it and the directories down to it last touched `days` ago. */
  const file = (path: string, days: number): void => {
    const at = new Date(Date.now() - days * DAY);
    mkdirSync(dirname(join(root, path)), { recursive: true });
    writeFileSync(join(root, path), 'x');
    for (let p = path; p !== '.' && p !== 'tmp/lol'; p = dirname(p))
      utimesSync(join(root, p), at, at);
  };
  const said = async (check: (r: Report) => Promise<void>) => {
    const removing: string[] = [];
    // What is said to go is still there when it is said.
    const r = report((text) => {
      const path = /^removing (.+) \(\d+[KM], \d+ days? old\)$/.exec(text)?.[1] ?? text;
      removing.push(existsSync(path) ? path : `${path}: already gone`);
    });
    await check(r);
    return { text: r.lines.join('\n'), fixes: r.fixes, removing };
  };

  test("a gone seat's run logs are listed, and go with --prune; a fresh run's stay", async () => {
    const old = 'tmp/lol/test@gone/20261201T101010-12-abcd';
    const live = 'tmp/lol/check/20261201T101010-13-abcd';
    file(`${old}/01-build.log`, 3);
    symlinkSync(basename(old), join(root, 'tmp/lol/test@gone/last'));
    file(`${live}/01-build.log`, 0);
    const listed = await said((r) => scratchDir(r, run, root, false));
    expect(listed.text).toMatch(
      /1 run log\(s\) older.* \(bin\/doctor --prune\).*\n.*abcd \(\d+K, 3 days old\)/,
    );
    expect(listed.removing).toEqual([]);
    expect(existsSync(join(root, old))).toBe(true);
    const pruned = await said((r) => scratchDir(r, run, root, true));
    expect(pruned.removing).toEqual([join(root, old)]);
    expect(pruned.text).toContain('removed 1 run log(s)');
    expect(readdirSync(join(root, 'tmp/lol'))).toEqual(['check']);
    expect(existsSync(join(root, live))).toBe(true);
  });

  test('what lol saved from being lost is never named for deletion, however big and old', async () => {
    file('tmp/lol/kept/notes.csv', 9);
    file('tmp/lol/dump/heap.bin', 9);
    const huge: Runner = async (argv, options) =>
      argv[0] === 'du'
        ? {
            ...(await answer(0)),
            stdout: argv
              .slice(1)
              .filter((a) => a.startsWith('/'))
              .map((p) => `204800\t${p}\n`)
              .join(''),
          }
        : run(argv, options);
    const { text } = await said((r) => scratchDir(r, huge, root, true));
    expect(text).toContain("rm -rf 'tmp/lol/dump'");
    expect(text).not.toMatch(/rm -rf \S*kept/);
    expect(text).toMatch(/tmp\/lol\/kept \(.*\): files lol saved.*look first/);
    expect(existsSync(join(root, 'tmp/lol/kept/notes.csv'))).toBe(true);
  });

  test("only a script's own directory of a run goes, and only when no log in it is new", async () => {
    const RUN = '20261201T101010-12-abcd';
    const outside = mkdtempSync(join(root, 'outside-'));
    const kept = [
      'tmp/lol/mine/2024-1215/notes.txt', // looks like a pid and a random part
      `tmp/lol/mine/${RUN}/notes.txt`, // mine is no script
      'tmp/lol/check/2024-1215/notes.txt',
      `tmp/lol/check@A copy/${RUN}/notes.txt`, // nor is this a seat
      `${basename(outside)}/${RUN}/notes.txt`,
    ];
    for (const path of kept) file(path, 9);
    symlinkSync(outside, join(root, 'tmp/lol/test'));
    symlinkSync(join(outside, RUN), join(root, 'tmp/lol/check', RUN));
    // A soak that runs for days: nothing was added to its directory since the first.
    const soak = `tmp/lol/soak/${RUN}`;
    file(`${soak}/run/01-soak.log`, 3);
    file(`${soak}/run/02-now.log`, 0);
    for (const dir of [`${soak}/run`, soak])
      utimesSync(join(root, dir), new Date(0), new Date(Date.now() - 3 * DAY));
    const { text, removing } = await said((r) => scratchDir(r, run, root, true));
    expect(removing).toEqual([]);
    expect(text).not.toContain('run log(s)');
    for (const path of [...kept, `${soak}/run/01-soak.log`])
      expect([path, existsSync(join(root, path))]).toEqual([path, true]);
  });

  test('nothing goes through a tmp/lol that is a link', async () => {
    const run1 = 'elsewhere/check/20261201T101010-12-abcd/01-build.log';
    file(run1, 9);
    mkdirSync(join(root, 'tmp'));
    symlinkSync(join(root, 'elsewhere'), join(root, 'tmp/lol'));
    expect((await said((r) => scratchDir(r, run, root, true))).removing).toEqual([]);
    expect(existsSync(join(root, run1))).toBe(true);
  });

  test('what somebody made there is never removed: big and idle, its line; small, a sum', async () => {
    file('tmp/lol/clone/deep/objects', 3);
    file('tmp/lol/in use/objects', 3);
    file('tmp/lol/in use/new.txt', 0);
    utimesSync(join(root, 'tmp/lol/in use'), new Date(0), new Date(0)); // only the file is new
    file('tmp/lol/a.log', 3);
    file('tmp/lol/b.log', 3);
    file('tmp/lol/today.log', 0);
    // Files of 101 MiB for the disk's sake only in du's answer.
    const large: Runner = async (argv, options) => {
      const r = await run(argv, options);
      const grown = r.stdout.replace(/^\d+(?=\t.*\/(clone|in use)$)/gm, String(101 * 1024));
      return argv[0] === 'du' ? { ...r, stdout: grown } : r;
    };
    const { text, fixes } = await said((r) => scratchDir(r, large, root, true));
    expect(fixes).toBe(1);
    expect(text).toMatch(/FIX {3}tmp\/lol\/clone \(101M\), .*2 days: rm -rf 'tmp\/lol\/clone'$/m);
    expect(text).toMatch(/note {2}2 small ones in tmp\/lol .*2 days/);
    expect(readdirSync(join(root, 'tmp/lol'))).toHaveLength(5);
  });

  test("the tests' directories a kill left in a temp dir are listed, and stay", async () => {
    for (const name of ['lol-test-aB3dE9', 'lol-e2e-home-aB3dE9']) file(`${name}/x`, 2);
    file('lol-test-young1/x', 0);
    file('lol-1001/sock', 9); // lol's own
    file('lol-key-aB3dE9/id', 9);
    const { text, fixes } = await said((r) => testDirs(r, run, [root]));
    expect(text).toMatch(
      /2 directories of killed tests, .*\d+K:\n.*aB3dE9 \(\d+K, 2 days old\)\n.*aB3dE9/,
    );
    expect(text).not.toMatch(/young1|1001|key/);
    expect(fixes).toBe(0);
    expect(readdirSync(root)).toHaveLength(6); // bin/ too
  });

  test('a vcpkg tree no build dir names and nothing configured for 14 days goes', async () => {
    // Named by cmake/vcpkg_installed.cmake: 16 hex digits. Another name, or a link, is somebody's.
    const [old, named, recent, built] = ['0', '1', '2', '4'].map((c) => c.repeat(16)) as [
      string,
      string,
      string,
      string,
    ];
    for (const [key, days] of Object.entries({
      [old]: 20,
      [named]: 20,
      [recent]: 3,
      [built]: 20,
      mine: 20,
    }))
      file(`cache/${key}/vcpkg/manifest-info.json`, days);
    file(`cache/${built}/${TREE_USED}`, 2); // by another clone, configured long ago
    symlinkSync('mine', join(root, 'cache', '3'.repeat(16)));
    mkdirSync(join(root, 'build/debug'), { recursive: true });
    writeFileSync(
      join(root, 'build/debug/CMakeCache.txt'),
      `LOL_SHARED_VCPKG_DIR:INTERNAL=${join(root, 'cache', named)}\n`,
    );
    const look = (prune: boolean) =>
      said((r) => vcpkgTrees(r, run, join(root, 'cache'), [root], prune));
    expect((await look(false)).text).toMatch(
      /trees: 4, .*\n.*1 of them unused.*--prune.*\n.*\/0{16} \(/,
    );
    expect((await look(true)).text).toContain('removed 1');
    const left = [named, recent, '3'.repeat(16), built, 'mine'];
    expect(readdirSync(join(root, 'cache')).sort()).toEqual(left);
  });
});

describe('what makes a setup slow or answers wrong', () => {
  test('a Bun older than package.json asks for is a FIX', () => {
    const lines = (version: string) => {
      const r = report(() => undefined);
      bunVersion(r, version, '>=1.5.0');
      return `${r.fixes} ${r.lines.join('\n')}`;
    };
    expect(lines('1.4.9')).toMatch(/^1 {3}FIX {3}bun 1\.4\.9 .*>=1\.5\.0.*: bun upgrade$/);
    expect(lines('1.5.0')).toBe('0   ok    bun 1.5.0');
  });

  test('tests on a disk are a note that says why', async () => {
    const note = async (tmpfs: string): Promise<string> => {
      const r = report(() => undefined);
      await testDir(r, run, { tmpfs, disk: scratch, needMib: 1 });
      expect(r.fixes).toBe(0);
      return r.lines.join('\n');
    };
    expect(await note(join(scratch, 'no-tmpfs'))).toMatch(/note .*on disk.*not there.*slower/);
    expect(await note(mkdtempSync(join(scratch, 'shm-')))).toMatch(/ok .*TMPDIR on /);
  });

  test('gh logged out, and an hourly quota used up, are notes with what to do', async () => {
    const said = async (rest?: number): Promise<string> => {
      const r = report(() => undefined);
      const at = Date.parse('2026-12-23T12:04:00Z') / 1000;
      const headers = (n: number) => `X-Ratelimit-Remaining: ${n}\r\nX-Ratelimit-Reset: ${at}\r\n`;
      const gh = fakeRunner((argv) =>
        rest === undefined
          ? { code: 4 }
          : { stdout: headers(argv.includes('graphql') ? 4000 : rest) },
      );
      await github(r, gh.run, () => '/usr/bin/gh');
      expect(r.fixes).toBe(0);
      return r.lines.join('\n');
    };
    expect(await said()).toMatch(/note .*gh auth login/);
    expect(await said(0)).toMatch(/note .*REST quota is used up.*12:04 UTC\n.*ok .*4000 GraphQL/);
    expect(await said(9)).toMatch(/^ {2}ok .*9 REST/);
  });
});

describe('web/', () => {
  const said = async (dir: string, code: number, stdout = '', browsers: string[] = []) => {
    const r = report(() => undefined);
    await web(r, fakeRunner(() => ({ code, stdout })).run, dir, browsers);
    return { fixes: r.fixes, text: (r.lines as string[]).join('\n') };
  };

  test('a checkout without it says nothing', async () => {
    expect(await said(join(scratch, 'none'), 0)).toEqual({ fixes: 0, text: '' });
  });

  test('no packages is a FIX; what only its gate needs is a note', async () => {
    const dir = mkdtempSync(join(scratch, 'web-'));
    mkdirSync(join(dir, 'web'));
    writeFileSync(join(dir, 'web/package.json'), '{}');
    const bare = await said(dir, 1);
    expect(bare.fixes).toBe(1);
    expect(bare.text).toContain('FIX   web/ has no packages: (cd web && bun install)');
    expect(bare.text).toContain('note  docker does not answer');
    mkdirSync(join(dir, 'web/node_modules/.bin'), { recursive: true });
    writeFileSync(join(dir, 'web/node_modules/.bin/x'), '');
    const ready = await said(dir, 0, 'postgres\n', [join(dir, 'web/package.json')]);
    expect(ready.fixes).toBe(0);
    expect(ready.text).not.toContain('note');
    expect(ready.text).toContain('test services running (postgres)');
    expect(ready.text).toContain('down --volumes');
  });
});

describe('the caches', () => {
  const stats = (sizeKiB: number, maxKiB: number, cleanups: number): Runner =>
    fakeRunner(() => ({
      stdout: `cache_miss\t9\ncache_size_kibibyte\t${sizeKiB}\ncleanups_performed\t${cleanups}\nmax_cache_size_kibibyte\t${maxKiB}\n`,
    })).run;
  const ccacheLines = async (runner: Runner): Promise<string> => {
    const r = report(() => undefined);
    await ccache(r, runner, () => '/usr/bin/ccache');
    expect(r.fixes).toBe(0); // the size is the user's call
    return r.lines.join('\n');
  };

  test('a full ccache that evicts is a note with the line that grows it', async () => {
    const gib = 1024 * 1024;
    expect(await ccacheLines(stats(5.04 * gib, 5 * gib, 7538))).toMatch(
      /note .*5\.0 of 5\.0 GiB.*7538 cleanups.*ccache -M 20G/,
    );
    expect(await ccacheLines(stats(20 * gib, 20 * gib, 3))).toContain('ccache -M 40G');
  });

  test('room left, no limit, or an old ccache that does not say its limit: no note', async () => {
    const gib = 1024 * 1024;
    expect(await ccacheLines(stats(3 * gib, 5 * gib, 7538))).not.toContain('-M');
    expect(await ccacheLines(stats(30 * gib, 0, 7538))).not.toContain('-M');
  });

  test('clang-tidy results unused for 14 days are noted, and removed by --prune', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-doctor-tidy-'));
    try {
      const cache = new TidyCache(join(dir, 'lol-tidy'));
      const [used, old] = ['ab'.padEnd(64, '0'), 'cd'.padEnd(64, '0')];
      for (const key of [used, old]) cache.put(key, { log: '', dropped: 0 });
      const then = new Date(Date.now() - 15 * 86_400_000);
      utimesSync(join(cache.dir, 'cd', old.slice(2)), then, then);
      const lines = async (prune: boolean): Promise<string> => {
        const r = report(() => undefined);
        await tidyCache(r, run, cache.dir, prune);
        expect(r.fixes).toBe(0);
        return r.lines.join('\n');
      };
      expect(await lines(false)).toMatch(/2 clean results.*\n.*1 .*bin\/doctor --prune/);
      expect(await lines(true)).toContain('removed 1');
      expect(cache.get(used)).toBeDefined();
      expect(cache.get(old)).toBeUndefined();
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });
});
