import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { builds, doctor, linters } from './doctor';
import { type Runner, run } from './lib/exec';
import { shq } from './lib/terminal';

// A throwaway repo with an origin: every worktree state doctor tells apart. gh is absent (its
// auth check fails), so only git decides; HOME and vcpkg point into the temp dir.
const scratch = mkdtempSync(join(tmpdir(), 'lol-doctor-'));
const repo = join(scratch, 'repo');
const origin = join(scratch, 'origin.git');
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

  const report1 = await doctor(withEnv, repo, false);
  first = report1.lines.join('\n');
  expect(report1.fixes).toBeGreaterThan(0);
  pruned = (await doctor(withEnv, repo, true)).lines.join('\n');
  await git(repo, 'remote', 'set-url', 'origin', join(scratch, 'nowhere.git'));
  offline = (await doctor(withEnv, repo, false)).lines.join('\n');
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
  const v =
    (major: number): Runner =>
    () =>
      Promise.resolve({
        code: 0,
        stdout: `Ubuntu clang-format version ${major}.1.0\n`,
        stderr: '',
        timedOut: false,
        ms: 0,
      });
  test("only another LLVM major (22) is a FIX naming CI's, not ok", async () => {
    const r = { lines: [] as string[], fixes: 0 };
    await linters(r, v(22), (name) => (/-\d+$/.test(name) ? null : `/usr/bin/${name}`));
    expect(r.fixes).toBe(2);
    expect(r.lines.join('\n')).toContain('sudo apt-get install -y clang-tidy-19');
  });
  test('the pinned major is ok', async () => {
    const r = { lines: [] as string[], fixes: 0 };
    await linters(r, v(19), (name) => `/usr/bin/${name}`);
    expect(r.fixes).toBe(0);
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
        mkdirSync(join(root, 'build', d), { recursive: true });
      writeFileSync(join(root, 'build/bench/CMakeCache.txt'), '');
      writeFileSync(join(root, 'build/dist-linux/CMakeCache.txt'), '');
      writeFileSync(join(root, 'build/debug/CMakeCache.txt'), '');
      writeFileSync(join(root, 'build/debug/lol-deps.sha256'), 'an older set\n');
      const r = { lines: [] as string[], fixes: 0 };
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
