// CI and the local gate cannot drift: every CI job is either a leg bin/ci reproduces exactly, or a
// named job that grades nothing; each leg runs bin/check and nothing else builds; together the
// legs run every bin/check stage once per compiler and every tidy shard once.
import { describe, expect, test } from 'bun:test';
import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { STAGES } from './check';
import { CI_SCRIPT_JOBS, planFor, RELEASE_JOBS, WORKFLOW } from './ci';
import { LLVM_MAJOR } from './lib/llvm';
import { jobIds, jobRuns, parseLegs } from './lib/workflow';

const root = join(import.meta.dir, '..');
const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
const legs = parseLegs(workflow);

/** Jobs that grade nothing, and why each may exist without a bin/ci leg. */
const NOT_LEGS: Record<string, string> = {
  changes: 'path filter: decides whether the legs run',
  check: 'the one required check: aggregates the legs',
};

/** Jobs that grade by running one bin/ script, exactly as `bin/ci <job>` runs it locally. */
export const SCRIPT_JOBS: Record<string, string> = {
  'revert-guard': 'bin/revert-guard',
  'public-tree': 'bin/check-public-tree',
};

/** Pure, so the failing path is testable: the jobs that are neither a leg's job nor allowed. */
export const unmappedJobs = (ids: readonly string[], legJob: string): string[] =>
  ids.filter((id) => id !== legJob && !(id in NOT_LEGS) && !(id in SCRIPT_JOBS));

describe('every CI job maps to bin/ci or is a named non-grading job', () => {
  test('an unknown job is reported', () => {
    expect(unmappedJobs(['changes', 'build', 'lint'], 'build')).toEqual(['lint']);
  });

  test('a script job runs exactly its bin/ script, and bin/ci knows it', () => {
    for (const [job, script] of Object.entries(SCRIPT_JOBS)) {
      const runs = jobRuns(workflow, job);
      expect(runs.length).toBe(1);
      expect(runs[0]?.split(' ')[0]).toBe(script);
      expect(CI_SCRIPT_JOBS[job]).toBe(script);
    }
    expect(workflow).toMatch(/needs: \[changes, build, revert-guard, public-tree\]/);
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

  test("bin/check's public-tree step gets the private words from the Actions secret", () => {
    const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');
    const step = workflow.split(`- run: bin/check ${expr('matrix.args')}`)[1]?.split(/\n\s+- /)[0];
    // A live mapping on its own line: a commented-out one does not count.
    const binding = `PUBLIC_TREE_PRIVATE_WORDS: ${expr('secrets.PUBLIC_TREE_PRIVATE_WORDS')}`;
    expect(step?.split('\n').some((l) => l.trim() === binding)).toBe(true);
  });

  test('bin/ci hands bin/check exactly the leg', () => {
    const tidy4 = legs.find((l) => l.name === 'tidy-4');
    expect(tidy4 && planFor(tidy4)).toEqual({
      argv: ['bin/check', '--only', 'tidy'],
      env: { CC: 'clang-19', CXX: 'clang++-19', LOL_TIDY_SHARD: '4/4' },
    });
  });

  test('together: every stage, asan on both compilers, every tidy shard once', () => {
    // The stages each leg runs, from its bin/check arguments.
    const runs = (args: readonly string[]): string[] => {
      const list = (args[1] ?? '').split(',');
      if (args[0] === '--only') return list;
      if (args[0] === '--skip') return STAGES.filter((s) => !list.includes(s));
      return [...STAGES];
    };
    for (const stage of STAGES) expect(legs.some((l) => runs(l.args).includes(stage))).toBe(true);
    // asan is the stage whose verdict depends on the compiler; the rest are the same code.
    const asan = legs.filter((l) => runs(l.args).includes('asan')).map((l) => l.cxx);
    expect(asan.sort()).toEqual(['clang++-19', 'g++-14']);
    // Every other stage runs exactly once, except tidy, which runs once per shard.
    for (const stage of STAGES.filter((s) => s !== 'asan' && s !== 'tidy'))
      expect(legs.filter((l) => runs(l.args).includes(stage)).length).toBe(1);
    // k/n on every tidy leg, n = the number of tidy legs, each k once: no TU is left unlinted.
    const tidy = legs.filter((l) => l.args.join(' ') === '--only tidy');
    expect(tidy.length).toBeGreaterThan(0);
    for (const leg of tidy) expect(Number(leg.shard.split('/')[1])).toBe(tidy.length);
    expect(tidy.map((l) => Number(l.shard.split('/')[0])).sort((a, b) => a - b)).toEqual(
      Array.from({ length: tidy.length }, (_, i) => i + 1),
    );
  });
});

describe('release.yml jobs bin/ci reproduces', () => {
  const release = readFileSync(join(root, '.github', 'workflows', 'release.yml'), 'utf8');
  test('each runs exactly the command bin/ci runs, and signing waits for the bench', () => {
    for (const [job, argv] of Object.entries(RELEASE_JOBS)) {
      const runs = jobRuns(release, job.replace(/^release-/, ''));
      expect(runs).toEqual([argv.join(' ')]);
    }
    expect(release).toMatch(/needs: \[build, bench\]/);
  });
});

describe('tool versions', () => {
  // The whole Install tools step: the packages are chosen per leg there.
  const install = workflow.split('- name: Install tools')[1]?.split(/\n\s+- /)[0] ?? '';

  test('CI installs the LLVM major the local gate pins, for every LLVM tool and Clang leg', () => {
    for (const tool of ['clang-format', 'clang-tidy', 'clang'])
      expect(install).toContain(`${tool}-${LLVM_MAJOR}`);
    const majors = [...install.matchAll(/clang(?:-format|-tidy|-rt)?-(\d+)/g)].map((m) =>
      Number(m[1]),
    );
    expect(new Set(majors)).toEqual(new Set([LLVM_MAJOR]));
    for (const leg of legs.filter((l) => l.cxx.startsWith('clang')))
      expect(leg.cxx).toBe(`clang++-${LLVM_MAJOR}`);
  });

  /**
   * Pure so the guard is proven against both the workflow and a step with the loop taken out.
   * The bare sources.list.d glob covers .list and .sources; a narrower glob misses a format.
   */
  const microsoftAptSourceRemovedBeforeUpdate = (step: string): boolean => {
    const lines = step.split('\n').filter((line) => !line.trimStart().startsWith('#'));
    const loop = lines.findIndex((line) =>
      /^\s*for\s+src\s+in\s+\/etc\/apt\/sources\.list\.d\/\*\s*;\s*do\s*$/.test(line),
    );
    const guard = lines.findIndex((line) => /\[\[\s+-f\s+"\$src"\s*\]\]/.test(line));
    const host = lines.findIndex(
      (line) =>
        /\bgrep\s+-qs\b/.test(line) &&
        line.replace(/\\/g, '').includes('packages.microsoft.com') &&
        line.includes('"$src"'),
    );
    const end = lines.findIndex((line) => /^\s*done\s*$/.test(line));
    const removal = lines.findIndex((line) => /^\s*sudo\s+rm\s+-f\s+"\$src"\s*$/.test(line));
    const update = lines.findIndex((line) => /^\s*sudo\s+apt-get\s+update\b/.test(line));
    const at = [loop, guard, host, removal, end, update];
    if (at.some((index) => index < 0)) return false;
    // Everything that touches a source is inside the loop; nothing that removes one runs after apt.
    for (let i = 1; i < at.length; ++i) if ((at[i - 1] ?? -1) >= (at[i] ?? -1)) return false;
    // The update must still fail if the removal fails: no error is swallowed in this step.
    return !/\|\|\s*true/.test(step);
  };

  test('the unusable Microsoft apt source is removed before apt-get update', () => {
    // Run 49769593563 died at this step on a 403 from packages.microsoft.com: no package
    // lol installs needs it, so the source must be gone before apt resolves anything.
    expect(workflow).toContain('- name: Install tools'); // fail closed if the step is absent
    expect(microsoftAptSourceRemovedBeforeUpdate(install)).toBe(true);
  });

  test('the guard rejects no loop, a .list-only glob and a swallowed apt error', () => {
    // The same predicate, with the old step's loop deleted: it must go red on the old behavior.
    const withoutLoop = install
      .split('\n')
      .filter(
        (line) =>
          !line.includes('/etc/apt/sources.list.d/') &&
          !line.includes('$src') &&
          !line.replace(/\\/g, '').includes('packages.microsoft.com'),
      )
      .join('\n');
    expect(microsoftAptSourceRemovedBeforeUpdate(withoutLoop)).toBe(false);
    expect(
      microsoftAptSourceRemovedBeforeUpdate(
        install.replace('/etc/apt/sources.list.d/*', '/etc/apt/sources.list.d/*.list'),
      ),
    ).toBe(false);
    expect(
      microsoftAptSourceRemovedBeforeUpdate(
        install.replace('sudo apt-get update -qq', 'sudo apt-get update -qq || true'),
      ),
    ).toBe(false);
  });
});

/**
 * The `uses:` lines not pinned to a full commit sha with its release in a comment. A tag can be
 * moved to other code; a sha cannot, and the release workflow signs with what these actions run.
 */
export const unpinnedActions = (text: string): string[] =>
  [...text.matchAll(/^\s*(?:- )?uses: (.*)$/gm)]
    .map((m) => (m[1] ?? '').trim())
    .filter((ref) => !/^[\w.-]+\/[\w./-]+@[0-9a-f]{40} # v\d+\.\d+\.\d+$/.test(ref));

/** The files GitHub runs as workflows: both extensions count. */
export const workflowFiles = (names: readonly string[]): string[] =>
  names.filter((f) => /\.ya?ml$/.test(f));

describe('every action is pinned to a commit', () => {
  test('a .yaml workflow is checked like a .yml one', () => {
    expect(workflowFiles(['ci.yml', 'nightly.yaml', 'README.md', 'x.yml.bak'])).toEqual([
      'ci.yml',
      'nightly.yaml',
    ]);
  });

  test('a tag, a short sha or a sha without its release is reported', () => {
    const text = [
      '      - uses: actions/checkout@v7',
      '        uses: actions/cache/save@55cc834',
      '      - uses: oven-sh/setup-bun@0c5077e51419868618aeaa5fe8019c62421857d6',
      '      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1',
    ].join('\n');
    expect(unpinnedActions(text)).toEqual([
      'actions/checkout@v7',
      'actions/cache/save@55cc834',
      'oven-sh/setup-bun@0c5077e51419868618aeaa5fe8019c62421857d6',
    ]);
  });

  test('in every workflow', () => {
    const dir = join(root, '.github', 'workflows');
    for (const file of workflowFiles(readdirSync(dir))) {
      expect({ file, unpinned: unpinnedActions(readFileSync(join(dir, file), 'utf8')) }).toEqual({
        file,
        unpinned: [],
      });
    }
  });
});
