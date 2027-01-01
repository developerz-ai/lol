import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { buildCommand, clearCaches, type IntegrateOptions, integrate, openPrs } from './integrate';
import { run } from './lib/exec';
import { fakeRunner } from './lib/fake-runner';

// A throwaway repo with a bare origin and branches that merge cleanly, conflict, or break the
// "build" (a file holding BROKEN fails it, like a compiler would).
const scratch = mkdtempSync(join(tmpdir(), 'lol-integrate-'));
const repo = join(scratch, 'repo');
const env = {
  HOME: scratch,
  GIT_CONFIG_NOSYSTEM: '1',
  GIT_AUTHOR_NAME: 't',
  GIT_AUTHOR_EMAIL: 't@example.com',
  GIT_COMMITTER_NAME: 't',
  GIT_COMMITTER_EMAIL: 't@example.com',
};
const git = async (...args: string[]): Promise<void> => {
  const r = await run(['git', ...args], { cwd: repo, env });
  if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
};
const branch = async (name: string, file: string, content: string): Promise<void> => {
  await git('switch', '-q', '-c', name, 'main');
  writeFileSync(join(repo, file), `${content}\n`);
  await git('add', file);
  await git('commit', '-qm', name);
  await git('push', '-q', 'origin', name);
  await git('switch', '-q', 'main');
};

const BUILD = 'if grep -l BROKEN ./*.txt; then echo "c.txt:1:1: error: planted"; exit 1; fi';
const PASS = 'echo "100% tests passed, 0 tests failed out of 3"';
// The tests see exactly what merged: a backed-out target's files must be gone.
const CLEAN = `if [ -e c.txt ]; then echo "c.txt leaked"; exit 1; fi; ${PASS}`;
const options = (targets: string[], test = PASS): IntegrateOptions => ({
  root: repo,
  targets,
  run: (argv, o = {}) => run(argv, { ...o, env: { ...env, ...o.env } }),
  build: BUILD,
  test,
  env: { ULTIMATE_HEAVY_HOLD: 'test' },
  write: (t) => out.push(t),
  id: 'test',
});
let out: string[] = [];
const leftovers = async (): Promise<string> =>
  (await run(['git', 'worktree', 'list'], { cwd: repo })).stdout.trim().split('\n').length +
  (await run(['git', 'branch', '--list', 'integrate-*'], { cwd: repo })).stdout.trim();

beforeAll(async () => {
  await run(['git', 'init', '-q', '--bare', join(scratch, 'origin.git')], { env });
  await run(['git', 'init', '-q', '-b', 'main', repo], { env });
  writeFileSync(join(repo, 'a.txt'), 'base\n');
  writeFileSync(join(repo, '.gitignore'), '/.claude/worktrees/\n/tmp/\n');
  await git('add', '-A');
  await git('commit', '-qm', 'base');
  await git('remote', 'add', 'origin', join(scratch, 'origin.git'));
  await git('push', '-q', '-u', 'origin', 'main');
  await branch('ok', 'b.txt', 'fine');
  await branch('c1', 'a.txt', 'one');
  await branch('c2', 'a.txt', 'two');
  await branch('broken', 'c.txt', 'BROKEN');
  await branch('late', 'd.txt', 'fine');
}, 60_000);
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

describe('integrate: failures first', () => {
  test('a conflict, a breaking merge and an unknown branch, each named; no leftovers', async () => {
    out = [];
    expect(await integrate(options(['ok', 'c1', 'c2', 'broken', 'late', 'missing'], CLEAN))).toBe(
      1,
    );
    const text = out.join('');
    expect(text).toContain('ok: merged and built');
    expect(text).toContain('c1: merged and built');
    expect(text).toContain('c2: CONFLICT in a.txt');
    expect(text).toContain('broken: COMPILE ERROR once merged');
    expect(text).toContain('c.txt:1:1: error: planted');
    // Backed out to the pre-merge commit: the next target builds on ok + c1, not on broken.
    expect(text).toContain('late: merged and built');
    expect(text).toContain('missing: not found on origin');
    expect(text).toContain('tests pass on all 3 merged target(s)');
    expect(await leftovers()).toBe('1');
    expect(readFileSync(join(repo, 'tmp/lol/integrate/test/broken.log'), 'utf8')).toContain(
      'planted',
    );
  }, 60_000);

  test('an interrupt is never green: 130, and the worktree still goes', async () => {
    out = [];
    const controller = new AbortController();
    controller.abort();
    expect(await integrate({ ...options(['ok']), signal: controller.signal })).toBe(130);
    expect(out.join('')).toContain('interrupted');
    expect(await leftovers()).toBe('1');
  }, 60_000);

  test('failing tests are red and named', async () => {
    out = [];
    const failing =
      'echo "The following tests FAILED:"; printf "\\t  4 - store: x (Failed)\\n"; exit 8';
    expect(await integrate(options(['ok'], failing))).toBe(1);
    expect(out.join('')).toContain('4 - store: x (Failed)');
  }, 60_000);

  test('a failed PR query is an error, not "no open PRs"; forks are left out', async () => {
    const down = fakeRunner(() => ({ code: 1, stderr: 'HTTP 502' }));
    expect(await openPrs(down.run, repo).catch((e: unknown) => (e as Error).message)).toContain(
      'gh pr list failed',
    );
    const list = fakeRunner(() => ({
      stdout: JSON.stringify([
        { number: 21, isCrossRepository: false },
        { number: 9, isCrossRepository: true },
        { number: 13, isCrossRepository: false },
      ]),
    }));
    expect(await openPrs(list.run, repo)).toEqual(['13', '21']);
  });
});

// Failure first: with no VCPKG_ROOT exported, as bin/setup says is fine, CMake looked for vcpkg in
// /scripts, and the run said that origin/main itself does not build.
test('the build gets vcpkg and a compiler, and without one is refused: main is not blamed', async () => {
  const tools = join(scratch, 'tools');
  mkdirSync(tools);
  for (const tool of ['cmake', 'ninja']) writeFileSync(join(tools, tool), '', { mode: 0o755 });
  const path = process.env['PATH'];
  process.env['PATH'] = tools;
  try {
    const { run: compiles } = fakeRunner(() => ({}));
    const home = join(scratch, 'somebody');
    const env: Record<string, string | undefined> = { HOME: home, CXX: 'g++-14' };
    const refused: unknown = await buildCommand(compiles, env).catch((e: unknown) => e);
    expect(refused).toMatchObject({ code: 75 });
    expect(String(refused)).toContain('no vcpkg at');
    const vcpkg = join(home, '.cache', 'lol-vcpkg');
    mkdirSync(vcpkg, { recursive: true });
    writeFileSync(join(vcpkg, 'vcpkg'), '');
    expect(await buildCommand(compiles, env)).toContain('cmake --preset debug');
    expect(env).toMatchObject({ VCPKG_ROOT: vcpkg, CC: 'gcc-14' });
    rmSync(join(tools, 'ninja'));
    expect(await buildCommand(compiles, env).catch((e: unknown) => e)).toMatchObject({ code: 75 });
    expect(await buildCommand(compiles, { LOL_INTEGRATE_BUILD: 'make' })).toBe('make');
  } finally {
    process.env['PATH'] = path;
  }
});

describe('integrate: green', () => {
  test('clean merges pass and leave nothing behind', async () => {
    out = [];
    expect(await integrate(options(['ok', 'c1']))).toBe(0);
    expect(out.join('')).toContain('bin/integrate: green');
    expect(await leftovers()).toBe('1');
  }, 60_000);
});

test('clearCaches never follows a symlinked build dir out of the worktree', () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol-caches-'));
  try {
    const shared = join(dir, 'shared');
    mkdirSync(shared, { recursive: true });
    writeFileSync(join(shared, 'CMakeCache.txt'), 'x');
    const tree = join(dir, 'tree');
    mkdirSync(join(tree, 'build', 'own'), { recursive: true });
    writeFileSync(join(tree, 'build', 'own', 'CMakeCache.txt'), 'x');
    symlinkSync(shared, join(tree, 'build', 'debug'));
    clearCaches(tree);
    expect(existsSync(join(tree, 'build', 'own', 'CMakeCache.txt'))).toBe(false);
    expect(existsSync(join(shared, 'CMakeCache.txt'))).toBe(true);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
