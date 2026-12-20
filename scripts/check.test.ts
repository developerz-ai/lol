// bin/check's two entry points over a fake runner: which steps a scoped run takes for the paths
// it is given, what the full gate runs per stage, and the exit codes they end with.

import { afterAll, describe, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { type Ctx, clangNote, full, scoped, stagesFrom, TSAN_LABELS } from './check';
import { EXIT, type ScriptExit } from './lib/exit';
import { fakeRunner, type Handler } from './lib/fake-runner';
import { Git } from './lib/git';
import { Steps } from './lib/log';

const root = join(import.meta.dir, '..');
const logs = mkdtempSync(join(tmpdir(), 'lol-check-test-'));
afterAll(() => rmSync(logs, { recursive: true, force: true }));

function ctx(handler: Handler, env: Record<string, string> = {}) {
  const fake = fakeRunner(handler);
  const quiet = { LOL_LOGS: logs, ...env };
  const c: Ctx = {
    root,
    run: fake.run,
    steps: new Steps({ script: 'bin/check', root, run: fake.run, env: quiet, write: () => {} }),
    git: new Git(fake.run, root),
    env: quiet,
  };
  return { c, calls: fake.calls };
}

const everyStep: Handler = (argv) => (argv[0] === 'git' ? { stdout: 'bin/check\n' } : {});
const names = (calls: (readonly string[])[]): string[] => calls.map((a) => a.slice(0, 2).join(' '));

describe('stagesFrom', () => {
  test('an unknown stage is a usage error, not skipped', () => {
    expect(() => stagesFrom('asan,nope', undefined)).toThrow('unknown stage nope');
  });
  test('--only and --skip keep the gate order', () => {
    expect(stagesFrom('tidy,format', undefined)).toEqual(['format', 'tidy']);
    expect(stagesFrom(undefined, 'asan,tidy,tsan,bench')).toEqual([
      'public-tree',
      'format',
      'scripts',
    ]);
  });
});

describe('scoped', () => {
  test('a red public tree is red, not a scoped pass', async () => {
    const { c } = ctx((argv) => (argv[0] === 'bin/check-public-tree' ? { code: 1 } : {}));
    const err = (await scoped(c, ['docs/idea/README.md']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.red);
  });

  test('prose builds nothing: the public tree, then 79', async () => {
    const { c, calls } = ctx(everyStep);
    expect(await scoped(c, ['docs/idea/README.md', 'README.md'])).toBe(EXIT.scoped);
    expect(names(calls)).toEqual(['bin/check-public-tree']);
  });

  test('a path that is neither in the tree nor deleted in git is bad usage, not a pass', async () => {
    const { c, calls } = ctx((argv) =>
      argv[1] === 'cat-file' ? { code: 128 } : everyStep(argv, {}),
    );
    const err = (await scoped(c, ['nosuchfile.cpp']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.usage);
    expect(err.message).toContain('nosuchfile.cpp');
    expect(names(calls)).not.toContain('bin/check-public-tree');
  });

  test('a file deleted against the base still names its module: graded, 79', async () => {
    const deleted: Handler = (argv) =>
      argv[0] !== 'git'
        ? {}
        : argv.includes('--diff-filter=D')
          ? { stdout: 'docs/gone.md\0' }
          : { stdout: 'base\n' };
    const { c } = ctx(deleted);
    expect(await scoped(c, ['docs/gone.md'])).toBe(EXIT.scoped);
  });

  test('a src/lol change outside tooling checks the dependency rule before any build', async () => {
    const gone: Handler = (argv) =>
      argv[0] === 'git' && argv.includes('--diff-filter=D')
        ? { stdout: 'src/lol/net/gone.hpp\0' }
        : everyStep(argv, {});
    const { c, calls } = ctx(gone);
    // A deleted header: no format step, but its module's rule still holds.
    await scoped(c, ['src/lol/net/gone.hpp']).catch(() => undefined);
    const steps = names(calls).filter((n) => !n.startsWith('git '));
    expect(steps.slice(0, 2)).toEqual(['bin/check-public-tree', 'bun scripts/deps.ts']);
  });

  test('tooling runs the scripts stage, the dependency rule included', async () => {
    const { c, calls } = ctx(everyStep);
    expect(await scoped(c, ['scripts/check.ts'])).toBe(EXIT.scoped);
    const ran = names(calls);
    for (const step of ['bun install', 'bun x', 'bun test', 'bun scripts/deps.ts'])
      expect(ran).toContain(step);
  });
});

describe('full', () => {
  test('the stages selected, in order, and 0', async () => {
    const { c, calls } = ctx(everyStep);
    expect(await full(c, ['public-tree'])).toBe(EXIT.ok);
    expect(calls.map((a) => a.join(' '))).toEqual([
      'bin/check-public-tree --self-test',
      'bin/check-public-tree',
    ]);
  });

  test('a bad LOL_TIDY_SHARD is refused before anything runs', async () => {
    const { c, calls } = ctx(everyStep, { LOL_TIDY_SHARD: '5/4' });
    const err = (await full(c, ['public-tree']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.usage);
    expect(calls).toEqual([]);
  });
});

test('the tsan stage selects the [concurrency] and e2e labels', () => {
  expect(TSAN_LABELS.split('|').sort()).toEqual(['concurrency', 'e2e']);
});

test('a Clang build says in the summary that the GCC-only warnings are graded elsewhere', async () => {
  const said: string[] = [];
  const fake = fakeRunner(() => ({}));
  const c: Ctx = {
    root,
    run: fake.run,
    steps: new Steps({
      script: 'bin/check',
      root,
      run: fake.run,
      env: { LOL_LOGS: logs },
      write: (t) => said.push(t),
    }),
    git: new Git(fake.run, root),
    env: {},
  };
  clangNote(c, 'clang++-19');
  clangNote(c, 'g++-14');
  await c.steps.summary('green');
  expect(said.join('')).toContain('built with clang++-19: GCC-only warnings are graded by');
  expect(said.join('')).not.toContain('g++-14');
});
