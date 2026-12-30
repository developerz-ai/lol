import { describe, expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { type Carry, outputLines, warmPlan } from './ci-warm';
import { fakeRunner, line } from './lib/fake-runner';
import { jobBody, parseLegs } from './lib/workflow';

const root = join(import.meta.dir, '..');
const legs = parseLegs(readFileSync(join(root, '.github/workflows/ci.yml'), 'utf8'));
const sha = (c: string): string => c.repeat(40);
const env = {
  GITHUB_EVENT_NAME: 'push',
  GITHUB_REF: 'refs/heads/main',
  GITHUB_REPOSITORY: 'o/r',
  GITHUB_SHA: sha('a'),
  GITHUB_RUN_ID: '99',
  GITHUB_RUN_ATTEMPT: '1',
  LOL_PUSH_BEFORE: sha('b'),
  DEPS: 'dd',
};
const runsOf = (branch: string): string =>
  `repos/o/r/actions/workflows/ci.yml/runs?branch=${encodeURIComponent(branch)}&event=pull_request&status=success&per_page=20`;
const commits = 'repos/o/r/pulls/7/commits?per_page=100';
const artifacts = (...names: string[]) => ({
  artifacts: names.map((name) => ({ name, expired: false })),
});
const ccaches = ['gcc-14-1', 'gcc-14-2', 'clang-19-1', 'clang-19-2', 'tsan', 'macos-1', 'macos-2'];

interface World {
  readonly changed?: readonly string[];
  readonly gh?: Record<string, unknown>;
  /** The repository the pull request came from. */
  readonly from?: string;
}

/** A run of the branch, as GitHub lists it. */
const runOf = (id: number, head: string, over: Record<string, unknown> = {}) => ({
  id,
  head_sha: sha(head),
  conclusion: 'success',
  created_at: '2026-12-21T00:00:00Z',
  head_repository: { full_name: 'o/r' },
  ...over,
});

/** A merge of PR 7 (branch feat/x, commits c and d) into main: commit a on parent b, the tree the
 * PR's green run graded; two green runs of the branch, 12 on d and 11 on c. */
function world({ changed = ['src/lol/net/a.cpp'], gh = {}, from = 'o/r' }: World = {}) {
  const answers: Record<string, unknown> = {
    [`repos/o/r/commits/${sha('a')}/pulls`]: [
      {
        number: 7,
        merged_at: '2026-12-22T00:00:00Z',
        created_at: '2026-12-20T00:00:00Z',
        head: { sha: sha('d'), ref: 'feat/x', repo: { full_name: from } },
      },
    ],
    [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 7 }],
    [`repos/o/r/git/commits/${sha('d')}`]: { tree: { sha: sha('t') } },
    [`repos/o/r/compare/${sha('b')}...${sha('d')}`]: { status: 'ahead' },
    [`repos/o/r/actions/workflows/ci.yml/runs?head_sha=${sha('d')}&event=pull_request&per_page=1`]:
      {
        workflow_runs: [{ status: 'completed', conclusion: 'success', html_url: 'https://run/12' }],
      },
    [commits]: [{ sha: sha('c') }, { sha: sha('d') }],
    [runsOf('feat/x')]: { workflow_runs: [runOf(12, 'd'), runOf(11, 'c')] },
    'repos/o/r/actions/runs/12/artifacts?per_page=100': artifacts(),
    'repos/o/r/actions/runs/11/artifacts?per_page=100': artifacts(
      ...ccaches.map((name) => `objects-${name}`),
      'objects-tidy-1',
      'objects-tidy-2',
      'web-unit',
    ),
    ...gh,
  };
  return fakeRunner((argv) => {
    const l = line(argv);
    if (argv[0] === 'gh') {
      const answer = answers[argv[2] ?? ''];
      return answer === undefined
        ? { code: 1, stderr: 'HTTP 404' }
        : { stdout: JSON.stringify(answer) };
    }
    if (l.includes('--diff-filter=d')) return { stdout: changed.join('\0') };
    if (l.includes('--diff-filter=D')) return { stdout: '' };
    if (l.endsWith(' HEAD')) return { stdout: `${sha('a')}\n` };
    if (l.endsWith(' HEAD^1')) return { stdout: `${sha('b')}\n` };
    if (l.endsWith(' HEAD^{tree}')) return { stdout: `${sha('t')}\n` };
    return l.startsWith('git ') ? { stdout: '' } : undefined;
  });
}
const plan = (w: World = {}, over: Record<string, string> = {}) =>
  warmPlan(world(w).run, '.', legs, { ...env, ...over });
const names = (carry: readonly Carry[]): string[] => carry.map((c) => `${c.name}@${c.run}`);

describe("main's caches after a merge", () => {
  // Failure first: main compiled what the pull request had compiled, for up to 59 minutes.
  test("the pull request's objects and lint results are carried, and nothing is built", async () => {
    const p = await plan();
    expect(p.build).toBe(false);
    // The newest run had no leg (a page was fixed after the green one): the one before it has them.
    expect(names(p.carry)).toEqual([...ccaches.map((name) => `${name}@11`), 'tidy@11']);
    expect(p.carry[0]).toEqual({
      name: 'gcc-14-1',
      os: 'ubuntu-24.04',
      artifact: 'objects-gcc-14-1',
      run: 11,
      path: '~/.cache/ccache',
      key: `ccache-gcc-14-1-dd-main-${sha('a')}`,
    });
    expect(p.carry.at(-2)).toMatchObject({ os: 'macos-15', path: '~/Library/Caches/ccache' });
    expect(p.carry.at(-1)).toMatchObject({
      artifact: 'objects-tidy-*',
      path: '~/.cache/lol-tidy',
      key: `tidy-1-main-${sha('a')}991`,
    });
  });

  test('each leg from the newest run that has it', async () => {
    const p = await plan({
      gh: {
        'repos/o/r/actions/runs/12/artifacts?per_page=100': artifacts(
          'objects-tsan',
          'objects-tidy-1',
        ),
      },
    });
    expect(names(p.carry)).toEqual([
      'gcc-14-1@11',
      'gcc-14-2@11',
      'clang-19-1@11',
      'clang-19-2@11',
      'tsan@12',
      'macos-1@11',
      'macos-2@11',
      'tidy@12',
    ]);
  });

  test('nothing a compiler or clang-tidy reads was merged: main has every object already', async () => {
    const p = await plan({ changed: ['scripts/check.ts', 'bench/history.json', 'docs/x.md'] });
    expect(p).toMatchObject({ carry: [], build: false });
    expect(p.why).toContain('nothing compiled changed');
  });

  test('no artifact that is left, or a fork whose objects main does not take: built on main', async () => {
    const gone = { artifacts: [{ name: 'objects-tsan', expired: true }] };
    const expired = await plan({
      gh: { 'repos/o/r/actions/runs/11/artifacts?per_page=100': gone },
    });
    expect(expired).toMatchObject({ carry: [], build: true });
    // The fork's branch has artifacts of its own making; they are not even asked for.
    const w = world({ from: 'them/r' });
    expect(await warmPlan(w.run, '.', legs, env)).toMatchObject({ carry: [], build: true });
    expect(w.calls.filter((argv) => line(argv).includes('/artifacts'))).toEqual([]);
    expect(await plan({ gh: { [runsOf('feat/x')]: undefined } })).toMatchObject({ build: true });
  });

  // Failure first: with lint results alone to carry, no compiler's cache of main was filled.
  test('lint results but no objects: they are carried, and main builds the objects', async () => {
    const lint = artifacts('objects-tidy-1');
    const p = await plan({ gh: { 'repos/o/r/actions/runs/11/artifacts?per_page=100': lint } });
    expect(names(p.carry)).toEqual(['tidy@11']);
    expect(p.build).toBe(true);
    expect(p.why).toContain('no objects');
  });

  // Failure first: objects of a commit that was pushed away, from a run that ended red, became main's.
  test('only a green run on a commit that was merged, from before the merge, has objects for main', async () => {
    const others = {
      'a commit pushed away, in a red run': runOf(11, 'f', { conclusion: 'failure' }),
      'a red run': runOf(11, 'c', { conclusion: 'failure' }),
      'a commit pushed away': runOf(11, 'f'),
      'a fork that calls its branch the same': runOf(11, 'c', {
        head_repository: { full_name: 'them/r' },
      }),
      'after the merge': runOf(11, 'c', { created_at: '2026-12-22T00:00:01Z' }),
    };
    for (const [what, other] of Object.entries(others)) {
      // The merged head's own green run kept nothing.
      const p = await plan({
        gh: { [runsOf('feat/x')]: { workflow_runs: [runOf(12, 'd'), other] } },
      });
      expect({ what, carry: p.carry, build: p.build }).toEqual({ what, carry: [], build: true });
    }
    // Which commits were merged is not known: none is trusted.
    expect(await plan({ gh: { [commits]: undefined } })).toMatchObject({ carry: [], build: true });
  });

  test('new packages: the objects are carried, and main builds, for the packages', async () => {
    for (const f of ['vcpkg.json', 'vcpkg-ports/isocline/portfile.cmake', 'ci/triplets/x.cmake']) {
      const p = await plan({ changed: [f] });
      expect({ f, build: p.build, carried: p.carry.length }).toEqual({
        f,
        build: true,
        carried: ccaches.length + 1,
      });
    }
  });

  test('a merge ci.yml grades on main itself fills them there', async () => {
    expect(await plan({}, { LOL_PUSH_BEFORE: sha('c') })).toMatchObject({
      carry: [],
      build: false,
    });
  });

  test('git or gh that fails is no reason to stay cold: built on main', async () => {
    const broken = fakeRunner((argv) => {
      if (line(argv).includes('--diff-filter')) throw new Error('git exploded');
      return undefined;
    });
    const w = world();
    const p = await warmPlan(
      async (argv, options) =>
        line(argv).includes('--diff-filter') ? broken.run(argv, options) : w.run(argv, options),
      '.',
      legs,
      env,
    );
    expect(p).toMatchObject({ carry: [], build: true });
    expect(p.why).toContain('git exploded');
  });
});

test('stdout is exactly the three output lines', () => {
  expect(outputLines({ carry: [], build: true, why: 'a\nb' })).toBe(
    'carry=[]\nbuild=true\nwhy=a b\n',
  );
});

describe('warm.yml and ci.yml agree', () => {
  const ci = readFileSync(join(root, '.github/workflows/ci.yml'), 'utf8');
  const warm = readFileSync(join(root, '.github/workflows/warm.yml'), 'utf8');
  const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');

  test('what is carried goes under the path and the key ci.yml restores', async () => {
    const { carry } = await plan();
    const of = (name: string): Carry | undefined => carry.find((c) => c.name === name);
    // GitHub finds an entry by the text of its path as well as by its key.
    const build = jobBody(ci, 'build');
    expect(build).toContain(`path: ${of('tsan')?.path}\n          key: ${expr('env.CCACHE_KEY')}-`);
    expect(build).toContain(
      `ccache-${expr('env.CCACHE_LEG')}-${expr('steps.keys.outputs.deps')}-main-`,
    );
    expect(build).toContain(`{ path: ${of('tidy')?.path}, key: tidy-1-main-newest`);
    const macos = jobBody(ci, 'macos');
    expect(macos).toContain('matrix: { part: [1, 2] }');
    for (const part of ['1', '2']) {
      const mine = of(`macos-${part}`);
      expect(macos).toContain(`path: ${mine?.path}\n          key:`);
      expect(macos).toContain(`runs-on: ${mine?.os}`);
      expect(mine?.key).toBe(`ccache-macos-${part}-dd-main-${sha('a')}`);
    }
    expect(macos).toContain(
      `ccache-macos-${expr('matrix.part')}-${expr('steps.keys.outputs.deps')}-main-`,
    );
    // hashFiles, in all of them, over the same file.
    for (const text of [build, macos, warm])
      expect(text).toContain(expr("hashFiles('vcpkg.json')"));
  });

  test('every artifact it looks for is one ci.yml keeps, and only from this repository', async () => {
    const kept = ci.split(/\n\s+- name: /).filter((s) => /^Keep the .* for main/.test(s));
    expect(kept.length).toBe(3);
    for (const s of kept) {
      expect(s).toMatch(/env\.KEEPS == 'true'|head\.repo\.full_name == github\.repository/);
      // Failure first: a red leg kept 800 MB that no green run would ever hand over.
      expect(s.slice(0, s.indexOf('uses:'))).not.toMatch(/cancelled\(\)|always\(\)|failure\(\)/);
    }
    expect(jobBody(ci, 'build')).toMatch(
      /KEEPS: .*github\.event_name == 'pull_request' && github\.event\.pull_request\.head\.repo\.full_name == github\.repository/,
    );
    expect(jobBody(ci, 'build')).toContain(`name: objects-${expr('matrix.name')}`);
    expect(jobBody(ci, 'macos')).toContain(`name: objects-macos-${expr('matrix.part')}`);
  });

  test('the legs run on main only when the plan says so, after what was carried', () => {
    const job = jobBody(warm, 'legs');
    expect(job).toContain("needs.plan.outputs.build == 'true'");
    expect(job).toContain('needs: [plan, carry]');
    expect(job).toContain('uses: ./.github/workflows/ci.yml');
    expect(jobBody(warm, 'carry')).toContain(
      `include: ${expr('fromJSON(needs.plan.outputs.carry)')}`,
    );
  });
});
