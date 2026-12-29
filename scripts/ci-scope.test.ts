import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { gradedBefore, outputLines, scopeHere, takenVerdict } from './ci-scope';
import { everyLeg } from './lib/ci-scope';
import { fakeRunner, line } from './lib/fake-runner';
import type { Leg, WebLeg } from './lib/workflow';

const sha = (c: string): string => c.repeat(40);
const env = {
  GITHUB_EVENT_NAME: 'push',
  GITHUB_REF: 'refs/heads/main',
  GITHUB_REPOSITORY: 'o/r',
  LOL_PUSH_BEFORE: sha('b'),
};

/** A merge on main: HEAD a, parent b, tree t; its PR's head h; gh's answers overridable. */
function world(over: Record<string, unknown> = {}) {
  const gh: Record<string, unknown> = {
    [`repos/o/r/commits/${sha('a')}/pulls`]: [
      { number: 7, merged_at: '2026-12-20', head: { sha: sha('d') } },
    ],
    [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 7 }],
    [`repos/o/r/git/commits/${sha('d')}`]: { tree: { sha: sha('t') } },
    [`repos/o/r/compare/${sha('b')}...${sha('d')}`]: { status: 'ahead' },
    [`repos/o/r/actions/workflows/ci.yml/runs?head_sha=${sha('d')}&event=pull_request&per_page=1`]:
      {
        workflow_runs: [{ status: 'completed', conclusion: 'success', html_url: 'https://run/1' }],
      },
    ...over,
  };
  return fakeRunner((argv) => {
    const l = line(argv);
    if (l.endsWith(' HEAD')) return { stdout: `${sha('a')}\n` };
    if (l.endsWith(' HEAD^1')) return { stdout: `${sha('b')}\n` };
    if (l.endsWith(' HEAD^{tree}')) return { stdout: `${sha('t')}\n` };
    if (argv[0] === 'gh') {
      const answer = gh[argv[2] ?? ''];
      return answer === undefined
        ? { code: 1, stderr: 'HTTP 404' }
        : { stdout: JSON.stringify(answer) };
    }
    return undefined;
  });
}

describe('a merge takes its PR verdict only for the very tree the PR graded', () => {
  test('equal tree, up-to-date head, green PR run: taken, with the run link', async () => {
    expect(await takenVerdict(world().run, '.', env)).toBe('https://run/1');
  });

  test('another tree: everything runs', async () => {
    const w = world({ [`repos/o/r/git/commits/${sha('d')}`]: { tree: { sha: sha('x') } } });
    expect(await takenVerdict(w.run, '.', env)).toBeUndefined();
  });

  test('a head that did not contain main, a red or running PR run, no PR: not taken', async () => {
    const behind = world({
      [`repos/o/r/compare/${sha('b')}...${sha('d')}`]: { status: 'diverged' },
    });
    expect(await takenVerdict(behind.run, '.', env)).toBeUndefined();
    const runs = `repos/o/r/actions/workflows/ci.yml/runs?head_sha=${sha('d')}&event=pull_request&per_page=1`;
    const red = world({
      [runs]: { workflow_runs: [{ status: 'completed', conclusion: 'failure' }] },
    });
    expect(await takenVerdict(red.run, '.', env)).toBeUndefined();
    const busy = world({ [runs]: { workflow_runs: [{ status: 'in_progress' }] } });
    expect(await takenVerdict(busy.run, '.', env)).toBeUndefined();
    const none = world({ [`repos/o/r/commits/${sha('a')}/pulls`]: [] });
    expect(await takenVerdict(none.run, '.', env)).toBeUndefined();
  });

  test('a head two PRs share: the newest run may be the other PR one, so not taken', async () => {
    // PR 8 has the same head on another base: its green run graded another merge tree.
    const shared = world({
      [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 7 }, { number: 8 }],
    });
    expect(await takenVerdict(shared.run, '.', env)).toBeUndefined();
    const other = world({ [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 8 }] });
    expect(await takenVerdict(other.run, '.', env)).toBeUndefined();
  });

  test('a push of several commits, a PR run, a branch: never taken', async () => {
    expect(
      await takenVerdict(world().run, '.', { ...env, LOL_PUSH_BEFORE: sha('c') }),
    ).toBeUndefined();
    expect(
      await takenVerdict(world().run, '.', { ...env, GITHUB_EVENT_NAME: 'pull_request' }),
    ).toBeUndefined();
    expect(
      await takenVerdict(world().run, '.', { ...env, GITHUB_REF: 'refs/heads/x' }),
    ).toBeUndefined();
  });
});

const prEnv = {
  GITHUB_EVENT_NAME: 'pull_request',
  GITHUB_REF: 'refs/pull/7/merge',
  GITHUB_BASE_REF: 'main',
  GITHUB_HEAD_REF: 'feat/x',
  GITHUB_REPOSITORY: 'o/r',
};
const greenRuns =
  'repos/o/r/actions/workflows/ci.yml/runs?branch=feat%2Fx&event=pull_request&status=success&per_page=5';
const greenRun = (head: string, over: Record<string, unknown> = {}) => ({
  head_sha: sha(head),
  html_url: `https://run/${head}`,
  conclusion: 'success',
  head_repository: { full_name: 'o/r' },
  ...over,
});

/** A push to PR 7: base b, head e, and an earlier head d with a green run; git and gh overridable. */
function push(gh: Record<string, unknown> = {}, changed: readonly string[] = []) {
  const answers: Record<string, unknown> = {
    [greenRuns]: { workflow_runs: [greenRun('d')] },
    [`repos/o/r/compare/${sha('b')}...${sha('d')}`]: { status: 'ahead' },
    [`repos/o/r/compare/${sha('d')}...${sha('e')}`]: { status: 'ahead' },
    [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 7 }],
    'repos/o/r/issues/7/events?per_page=100': [{ event: 'labeled' }],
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
    if (l.endsWith(' HEAD^1')) return { stdout: `${sha('b')}\n` };
    if (l.endsWith(' HEAD^2')) return { stdout: `${sha('e')}\n` };
    if (l.startsWith('git fetch ')) return {};
    // Against the earlier head only what came after it differs; against the base, the C++ too.
    if (l.includes('--diff-filter=d'))
      return { stdout: [...changed, ...(l.endsWith(sha('d')) ? [] : ['src/a.cpp'])].join('\0') };
    return l.startsWith('git ') ? { stdout: '' } : undefined;
  });
}

describe('a later push to a PR grades what came after its last green run', () => {
  test('an earlier head of this PR on this main, green: the change is against it', async () => {
    const p = push();
    expect(await gradedBefore(p.run, '.', prEnv)).toEqual({ head: sha('d'), url: 'https://run/d' });
    expect(p.calls.map(line)).toContain(`git fetch --quiet --depth=1 origin ${sha('d')}`);
  });

  const no = async (gh: Record<string, unknown>, env = {}) =>
    expect(await gradedBefore(push(gh).run, '.', { ...prEnv, ...env })).toBeUndefined();

  test('main moved on, or the branch was pushed over: not that run', async () => {
    await no({ [`repos/o/r/compare/${sha('b')}...${sha('d')}`]: { status: 'diverged' } });
    await no({ [`repos/o/r/compare/${sha('d')}...${sha('e')}`]: { status: 'diverged' } });
  });

  test('no green run, a fork that calls its branch the same, an answer gh does not give', async () => {
    await no({ [greenRuns]: { workflow_runs: [] } });
    await no({ [greenRuns]: { workflow_runs: [greenRun('d', { conclusion: 'failure' })] } });
    await no({
      [greenRuns]: { workflow_runs: [greenRun('d', { head_repository: { full_name: 'x/r' } })] },
    });
    await no({ [greenRuns]: undefined });
  });

  test('a head of two PRs, and a PR that had another base: that run graded another tree', async () => {
    await no({ [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 7 }, { number: 8 }] });
    await no({ [`repos/o/r/commits/${sha('d')}/pulls`]: [{ number: 8 }] });
    await no({ 'repos/o/r/issues/7/events?per_page=100': [{ event: 'base_ref_changed' }] });
    await no({ 'repos/o/r/issues/7/events?per_page=100': undefined });
  });

  test('a push to main, a stacked PR: never asked', async () => {
    await no({}, { GITHUB_EVENT_NAME: 'push' });
    await no({}, { GITHUB_BASE_REF: 'feat/y' });
  });

  test('the newest run is of before main was merged in, the one below it too: none', async () => {
    const runs = { [greenRuns]: { workflow_runs: [greenRun('f'), greenRun('d')] } };
    expect((await gradedBefore(push(runs).run, '.', prEnv))?.url).toBe('https://run/d');
  });

  const running = async (gh: Record<string, unknown>, changed: readonly string[]) => {
    const { run } = push(gh, changed);
    const scope = await scopeHere(run, join(import.meta.dir, '..'), legs, prEnv);
    return { legs: scope.legs.filter((c) => c.runs).map((c) => c.leg.name), why: scope.why };
  };

  test('a script or prose after it: no leg; code or the gate itself: the build legs', async () => {
    const script = await running({}, ['scripts/pr-wait.ts', 'docs/idea/x.md']);
    expect(script.legs).toEqual([]);
    expect(script.why).toContain('; since https://run/d');
    expect((await running({}, ['src/b.cpp'])).legs).toEqual(['clang-19', 'gcc-14']);
    expect((await running({}, ['scripts/check.ts'])).legs).toEqual(['clang-19', 'gcc-14']);
  });

  test('without it the whole PR counts', async () => {
    const all = await running({ [greenRuns]: { workflow_runs: [] } }, ['docs/idea/x.md']);
    expect(all.legs).toEqual(['clang-19', 'gcc-14']);
    expect(all.why).not.toContain('since');
  });
});

const legs: Leg[] = [
  {
    name: 'clang-19',
    cc: 'c',
    cxx: 'c++',
    args: ['--only', 'asan,e2e'],
    shard: '1/1',
    part: '1/1',
    nightly: false,
  },
  {
    name: 'gcc-14',
    cc: 'g',
    cxx: 'g++',
    args: ['--only', 'asan'],
    shard: '1/1',
    part: '1/1',
    nightly: false,
  },
];

test('an error of its own runs every leg the event has (fails closed), and says so', async () => {
  const { run } = fakeRunner(() => {
    throw new Error('git exploded');
  });
  const all = [...legs, { ...legs[1], name: 'gcc-16', nightly: true } as Leg];
  for (const [event, last] of [
    ['pull_request', []],
    ['push', []],
    ['schedule', ['gcc-16']],
    ['workflow_dispatch', ['gcc-16']],
  ] as const) {
    const scope = await scopeHere(run, join(import.meta.dir, '..'), all, {
      GITHUB_EVENT_NAME: event,
    });
    const running = scope.legs.filter((c) => c.runs).map((c) => c.leg.name);
    expect({ event, running }).toEqual({ event, running: ['clang-19', 'gcc-14', ...last] });
    expect(scope.why).toContain('scope failed (git exploded)');
  }
});

const webLegs: WebLeg[] = [{ name: 'web-unit', part: 'unit,job' }];

test('stdout is exactly the four output lines', () => {
  expect(outputLines(everyLeg(legs, 'x'), webLegs, undefined)).toBe(
    'legs=[{"name":"clang-19","cc":"c","cxx":"c++","args":"--only asan,e2e","shard":"1/1","part":"1/1"},' +
      '{"name":"gcc-14","cc":"g","cxx":"g++","args":"--only asan","shard":"1/1","part":"1/1"}]\n' +
      'web=[{"name":"web-unit","part":"unit,job"}]\nwhy=x: every leg\ntaken=\n',
  );
  // Taken: every leg's verdict. The lint job is none of them and runs again.
  expect(outputLines(everyLeg(legs, 'x'), webLegs, 'https://run/1')).toBe(
    "legs=[]\nweb=[]\nwhy=this tree is the one its PR's green run graded: lint only\ntaken=https://run/1\n",
  );
});

test('warm: the legs with a cache that a taken verdict left out, else none', () => {
  const every = everyLeg(
    ['clang-19', 'clang-19-e2e', 'bench', 'tidy-1'].map((name) => ({ ...legs[0], name }) as Leg),
    'x',
  );
  const names = (out: string) =>
    (JSON.parse(/^legs=(.*)$/m.exec(out)?.[1] ?? '') as { name: string }[]).map((l) => l.name);
  const taken = outputLines(every, webLegs, 'https://run/1', true);
  expect(names(taken)).toEqual(['clang-19', 'tidy-1']);
  expect(taken).toContain('\nweb=[]\n');
  expect(names(outputLines(every, webLegs, undefined, true))).toEqual([]); // ci.yml builds on main itself
});
