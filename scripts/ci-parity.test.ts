// CI and the local gate cannot drift: every CI job is either a leg bin/ci reproduces exactly, or a
// named job that grades nothing; each leg runs bin/check and nothing else builds; together the
// legs run every bin/check stage once per compiler and every tidy shard once.
import { describe, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { full, HELP, STAGES } from './check';
import { CI_SCRIPT_JOBS, planFor, WORKFLOW } from './ci';
import { fakeRunner } from './lib/fake-runner';
import { Git } from './lib/git';
import { LLVM_MAJOR } from './lib/llvm';
import { Steps } from './lib/log';
import { jobIds, parseLegs } from './lib/workflow';

const root = join(import.meta.dir, '..');
const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
const legs = parseLegs(workflow);
const PAGES_WORKFLOW = '.github/workflows/pages.yml';
const pages = readFileSync(join(root, PAGES_WORKFLOW), 'utf8');

/** Jobs that grade nothing, and why each may exist without a bin/ci leg. */
const NOT_LEGS: Record<string, string> = {
  changes: 'path filter: decides whether the legs run',
  check: 'the one required check: aggregates the legs',
};

/** Jobs that grade by running one bin/ script, exactly as `bin/ci <job>` runs it locally. */
export const SCRIPT_JOBS: Record<string, string> = { 'revert-guard': 'bin/revert-guard' };

/** Pure, so the failing path is testable: the jobs that are neither a leg's job nor allowed. */
export const unmappedJobs = (ids: readonly string[], legJob: string): string[] =>
  ids.filter((id) => id !== legJob && !(id in NOT_LEGS) && !(id in SCRIPT_JOBS));

describe('every CI job maps to bin/ci or is a named non-grading job', () => {
  test('an unknown job is reported', () => {
    expect(unmappedJobs(['changes', 'build', 'lint'], 'build')).toEqual(['lint']);
  });

  test('a script job runs exactly its bin/ script, and bin/ci knows it', () => {
    for (const [job, script] of Object.entries(SCRIPT_JOBS)) {
      const body =
        workflow
          .split(new RegExp(`^ {2}${job}:\\s*$`, 'm'))[1]
          ?.split(/^ {2}[a-z0-9_-]+:\s*$/m)[0] ?? '';
      const runs = [...body.matchAll(/^\s+- run: (.*)$/gm)].map((m) => m[1] ?? '');
      expect(runs.length).toBe(1);
      expect(runs[0]?.split(' ')[0]).toBe(script);
      expect(CI_SCRIPT_JOBS[job]).toBe(script);
    }
    expect(workflow).toMatch(/needs: \[changes, build, revert-guard\]/);
  });

  test('the workflow has no unmapped job', () => {
    expect(unmappedJobs(jobIds(workflow), 'build')).toEqual([]);
    expect(legs.length).toBeGreaterThan(0);
  });
});

describe('the legs', () => {
  test('the build job runs bin/check with the leg args and shard, and nothing else builds', () => {
    // GitHub expressions, matched as text.
    const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');
    expect(workflow).toContain(`run: bin/check ${expr('matrix.args')}`);
    expect(workflow).toContain(`LOL_TIDY_SHARD: ${expr("matrix.shard || '1/1'")}`);
    expect(workflow).not.toMatch(/run: .*\b(cmake|ctest|bin\/tidy|bun test)\b/);
  });

  test('bin/ci hands bin/check exactly the leg', () => {
    const tidy4 = legs.find((l) => l.name === 'tidy-4');
    expect(tidy4 && planFor(tidy4)).toEqual({
      argv: ['bin/check', '--only', 'tidy'],
      env: { CC: 'clang-19', CXX: 'clang++-19', LOL_TIDY_SHARD: '4/4' },
    });
  });

  test('together: every stage once per compiler leg, every tidy shard once', () => {
    const compilerLegs = legs.filter((l) => l.args[0] === '--skip');
    expect(compilerLegs.map((l) => l.cxx)).toEqual(['g++-14', 'clang++-19']);
    for (const leg of compilerLegs) {
      const skipped = (leg.args[1] ?? '').split(',');
      const others = legs
        .filter((l) => l.args[0] === '--only')
        .flatMap((l) => (l.args[1] ?? '').split(','));
      for (const stage of STAGES)
        expect(skipped.includes(stage) ? others : [stage]).toContain(stage);
    }
    // k/n on every tidy leg, n = the number of tidy legs, each k once: no TU is left unlinted.
    const tidy = legs.filter((l) => l.args.join(' ') === '--only tidy');
    expect(tidy.length).toBeGreaterThan(0);
    for (const leg of tidy) expect(Number(leg.shard.split('/')[1])).toBe(tidy.length);
    expect(tidy.map((l) => Number(l.shard.split('/')[0])).sort((a, b) => a - b)).toEqual(
      Array.from({ length: tidy.length }, (_, i) => i + 1),
    );
  });
});

describe('the pages workflow gates are run by bin/check', () => {
  test('bun test site is run by the gate', () => {
    expect(pages).toMatch(/^\s+- run: bun test site$/m);
  });

  test('the site build is run by the gate, offline and still a single stage', () => {
    expect(pages).toMatch(/^\s+- run: bun site\/build\.ts$/m);
    expect(HELP).not.toMatch(/^ {2}site\s/m);
    expect(STAGES).not.toContain('site');
  });

  test('the scripts stage invokes both site gates', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-ci-parity-'));
    try {
      const fake = fakeRunner(() => ({}));
      const steps = new Steps({
        script: 'bin/check',
        root: dir,
        run: fake.run,
        env: {},
        write: () => {},
      });
      await full({ root: dir, run: fake.run, steps, git: new Git(fake.run, dir), env: {} }, [
        'scripts',
      ]);
      expect(fake.calls).toContainEqual(['bun', 'test', 'site']);
      expect(fake.calls).toContainEqual(['bun', 'site/build.ts', '--offline']);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe('tool versions', () => {
  test('CI installs the LLVM major the local gate pins, for every LLVM tool and Clang leg', () => {
    const install = /apt-get install[^\n]*/.exec(workflow)?.[0] ?? '';
    for (const tool of ['clang-format', 'clang-tidy', 'clang'])
      expect(install).toContain(`${tool}-${LLVM_MAJOR}`);
    const majors = [...install.matchAll(/clang(?:-format|-tidy|-rt)?-(\d+)/g)].map((m) =>
      Number(m[1]),
    );
    expect(new Set(majors)).toEqual(new Set([LLVM_MAJOR]));
    for (const leg of legs.filter((l) => l.cxx.startsWith('clang')))
      expect(leg.cxx).toBe(`clang++-${LLVM_MAJOR}`);
  });
});
