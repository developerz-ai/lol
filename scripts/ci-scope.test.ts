import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import {
  branchObjects,
  gradedBefore,
  gradedBeside,
  outputLines,
  scopeHere,
  takenVerdict,
} from './ci-scope';
import { everyLeg, legsJson } from './lib/ci-scope';
import { fakeRunner, line } from './lib/fake-runner';
import type { Leg, MacosLeg, WebLeg } from './lib/workflow';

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

const web: WebLeg[] = [
  { name: 'web-unit', part: 'unit,job' },
  { name: 'web-e2e', part: 'e2e' },
];
const macos: MacosLeg[] = [
  { name: '1', part: '1/2', args: '', nightly: false },
  { name: '2', part: '2/2', args: '', nightly: false },
  { name: 'slow', part: 'unit', args: '-L slow', nightly: true },
];
const others = { web, macos };
/** The names of each matrix in what ci-scope prints. */
const names = (out: string) =>
  Object.fromEntries(
    ['legs', 'web', 'macos'].map((job) => [
      job,
      (
        JSON.parse(new RegExp(`^${job}=(.*)$`, 'm').exec(out)?.[1] ?? '') as {
          name?: string;
          macos?: string;
        }[]
      ).map((m) => m.name ?? m.macos),
    ]),
  );

test('stdout is exactly the six output lines', () => {
  expect(outputLines(everyLeg(legs, 'x'), { web: web.slice(0, 1), macos })).toBe(
    'legs=[{"name":"clang-19","cc":"c","cxx":"c++","args":"--only asan,e2e","shard":"1/1","part":"1/1"},' +
      '{"name":"gcc-14","cc":"g","cxx":"g++","args":"--only asan","shard":"1/1","part":"1/1"}]\n' +
      'web=[{"name":"web-unit","part":"unit,job"}]\nmacos=[]\nobjects={}\nwhy=x: every leg\ntaken=\n',
  );
  // Taken: every leg's verdict. The lint job is none of them and runs again.
  expect(outputLines(everyLeg(legs, 'x'), others, { taken: 'https://run/1' })).toBe(
    "legs=[]\nweb=[]\nmacos=[]\nobjects={}\nwhy=this tree is the one its PR's green run graded: lint only\ntaken=https://run/1\n",
  );
  expect(outputLines(everyLeg(legs, 'x'), others, { objects: { tsan: 7 } })).toContain(
    '\nobjects={"tsan":7}\n',
  );
});

const named = (...all: string[]): Leg[] =>
  all.map((name) => ({ ...legs[0], name, nightly: name === 'gcc-16-1' }) as Leg);

test("macOS's machines run when GCC's first leg does, the nightly ones at night alone", () => {
  const all = named('gcc-14-1', 'bench', 'gcc-16-1');
  expect(names(outputLines(everyLeg(all, 'x'), others))['macos']).toEqual(['1', '2']);
  expect(names(outputLines(everyLeg(all, 'x', true), others))['macos']).toEqual(['1', '2', 'slow']);
  expect(names(outputLines(everyLeg(named('bench'), 'x'), others))['macos']).toEqual([]);
  expect(outputLines(everyLeg(all, 'x'), others)).toContain(
    '\nmacos=[{"macos":"1","part":"1/2","args":""},{"macos":"2","part":"2/2","args":""}]\n',
  );
});

// Failure first: a run by hand beside a pull request's ran 14 to 25 of its jobs again, on the same
// commit, and both waited for machines.
describe('a run by hand leaves to the pull request what its run on this commit grades', () => {
  const byHand = {
    GITHUB_EVENT_NAME: 'workflow_dispatch',
    GITHUB_REF: 'refs/heads/feat/x',
    GITHUB_REPOSITORY: 'o/r',
    GITHUB_SHA: sha('e'),
  };
  const api = 'repos/o/r';
  const runsOf = `${api}/actions/workflows/ci.yml/runs?head_sha=${sha('e')}&branch=feat%2Fx&event=pull_request&per_page=1`;
  const job = (name: string, status = 'in_progress', conclusion: string | null = null) => ({
    name,
    status,
    conclusion,
  });
  const scoped = job('changes', 'completed', 'success');
  const run = (over: Record<string, unknown> = {}) => ({
    workflow_runs: [{ id: 5, status: 'in_progress', html_url: 'https://run/5', ...over }],
  });

  /** gh's answers; a list of them is given one by one, the last one again and again. */
  async function beside(over: Record<string, unknown> = {}, env = {}) {
    const answers: Record<string, unknown> = {
      [`${api}/pulls?head=o:feat%2Fx&state=open&per_page=2`]: [
        { number: 7, base: { ref: 'main' } },
      ],
      [`${api}/compare/main...${sha('e')}`]: { status: 'ahead' },
      [`${api}/issues/7/events?per_page=100`]: [],
      [runsOf]: run(),
      [`${api}/actions/runs/5/jobs?per_page=100`]: {
        jobs: [
          scoped,
          job('bin/check (gcc-14-1)'),
          job('bin/check (tidy-1)'),
          job('bin/check (web-unit)', 'queued'),
          job('bin/check (tsan)', 'completed', 'success'),
          job('bin/check (bench)', 'completed', 'failure'),
          job('macos (1)'),
          job('macos (2)', 'completed', 'cancelled'),
        ],
      },
      ...over,
    };
    const w = fakeRunner((argv) => {
      const given = answers[argv[2] ?? ''];
      const answer = given instanceof Later ? given.next() : given;
      return answer === undefined
        ? { code: 1, stderr: 'HTTP 404' }
        : { stdout: JSON.stringify(answer) };
    });
    let slept = 0;
    const found = await gradedBeside(w.run, '.', { ...byHand, ...env }, async (ms) => {
      slept += ms;
    });
    return { found, slept };
  }
  class Later {
    constructor(private readonly answers: unknown[]) {}
    next(): unknown {
      return this.answers.length > 1 ? this.answers.shift() : this.answers[0];
    }
  }

  test('the jobs it has that are green or go on, and no other', async () => {
    const { found, slept } = await beside();
    expect(slept).toBe(0);
    expect(found?.url).toBe('https://run/5');
    const all = named('gcc-14-1', 'tsan', 'bench', 'gcc-16-1', 'tidy-1');
    const out = outputLines(everyLeg(all, 'by hand', true), others, { beside: found });
    // clang-tidy reads every file here and only the change's there; web/'s verdict wants all its parts.
    expect(names(out)).toEqual({
      legs: ['bench', 'gcc-16-1', 'tidy-1'],
      web: ['web-unit', 'web-e2e'],
      macos: ['2', 'slow'],
    });
    expect(out).toContain(
      '\nwhy=by hand: every leg but what https://run/5 grades: gcc-14-1, tsan, macos (1)\n',
    );
  });

  test("all of web/'s parts are there: none runs here", async () => {
    const jobs = [scoped, job('bin/check (web-unit)'), job('bin/check (web-e2e)')];
    const { found } = await beside({ [`${api}/actions/runs/5/jobs?per_page=100`]: { jobs } });
    expect(names(outputLines(everyLeg(legs, 'x'), others, { beside: found }))['web']).toEqual([]);
  });

  test('a run that has just begun is waited for, until its legs are known', async () => {
    const jobs = { jobs: [scoped, job('bin/check (tsan)')] };
    const { found, slept } = await beside({
      [runsOf]: new Later([{ workflow_runs: [] }, run()]),
      [`${api}/actions/runs/5/jobs?per_page=100`]: new Later([
        { jobs: [job('changes', 'queued')] },
        { jobs: [scoped] },
        jobs,
      ]),
    });
    expect([...(found?.jobs ?? [])]).toContain('bin/check (tsan)');
    expect(slept).toBe(30_000);
  });

  test('a run without a leg, for a last push of prose, is no reason to wait', async () => {
    const jobs = [
      scoped,
      job(['bin/check ($', '{{ matrix.name }})'].join(''), 'completed', 'skipped'),
    ];
    const { found, slept } = await beside({
      [`${api}/actions/runs/5/jobs?per_page=100`]: { jobs },
    });
    expect(slept).toBe(0);
    expect(outputLines(everyLeg(legs, 'x'), others, { beside: found })).toContain(
      `\nlegs=${legsJson(legs)}\n`.slice(1),
    );
  });

  test('no answer in three minutes: everything runs here', async () => {
    for (const never of [
      { [runsOf]: { workflow_runs: [] } },
      { [runsOf]: undefined },
      { [`${api}/actions/runs/5/jobs?per_page=100`]: undefined },
      { [`${api}/actions/runs/5/jobs?per_page=100`]: { jobs: [job('changes', 'queued')] } },
    ]) {
      const { found, slept } = await beside(never);
      expect(found).toBeUndefined();
      expect(slept).toBeLessThanOrEqual(180_000);
      expect(slept).toBeGreaterThan(150_000);
    }
  });

  test('its run is red or cancelled, or it graded other files: everything runs here, at once', async () => {
    const pulls = `${api}/pulls?head=o:feat%2Fx&state=open&per_page=2`;
    const open = { number: 7, base: { ref: 'main' } };
    for (const no of [
      { [runsOf]: run({ status: 'completed', conclusion: 'failure' }) },
      { [runsOf]: run({ status: 'completed', conclusion: 'cancelled' }) },
      { [pulls]: [] },
      { [pulls]: undefined },
      { [pulls]: [open, { ...open, number: 8 }] },
      { [pulls]: [{ ...open, base: { ref: 'feat/y' } }] },
      { [`${api}/compare/main...${sha('e')}`]: { status: 'diverged' } },
      { [`${api}/compare/main...${sha('e')}`]: undefined },
      { [`${api}/issues/7/events?per_page=100`]: [{ event: 'base_ref_changed' }] },
      { [`${api}/issues/7/events?per_page=100`]: undefined },
    ])
      expect({ no, ...(await beside(no)) }).toEqual({ no, found: undefined, slept: 0 });
  });

  test("main's runs by hand, the nightly, a pull request and a push leave nothing out", async () => {
    for (const env of [
      { GITHUB_REF: 'refs/heads/main' },
      { GITHUB_REF: 'refs/tags/v1.0.0' },
      { GITHUB_EVENT_NAME: 'schedule' },
      { GITHUB_EVENT_NAME: 'pull_request' },
      { GITHUB_EVENT_NAME: 'push' },
    ])
      expect((await beside({}, env)).found).toBeUndefined();
  });
});

// Failure first: what each push saved as caches drove main's out of GitHub's 10 GB, and the next run
// of everybody compiled half of its files again.
describe("a branch's run takes the objects its last runs kept", () => {
  const ofBranch = 'repos/o/r/actions/workflows/ci.yml/runs?branch=feat%2Fx&per_page=10';
  const kept = (id: number, ...artifacts: unknown[]) => ({
    [`repos/o/r/actions/runs/${id}/artifacts?per_page=100`]: { artifacts },
  });
  const ran = (id: number, from = 'o/r') => ({ id, head_repository: { full_name: from } });
  const objects = (gh: Record<string, unknown>, env: Record<string, string> = {}) =>
    branchObjects(
      fakeRunner((argv) => {
        const answer = gh[argv[2] ?? ''];
        return answer === undefined
          ? { code: 1, stderr: 'HTTP 404' }
          : { stdout: JSON.stringify(answer) };
      }).run,
      '.',
      { ...prEnv, LOL_HEAD_REPO: 'o/r', ...env },
    );
  const two = {
    [ofBranch]: { workflow_runs: [ran(9), ran(8)] },
    ...kept(9, { name: 'objects-tsan' }, { name: 'objects-tidy-1' }, { name: 'web-unit' }),
    ...kept(8, { name: 'objects-tsan' }, { name: 'objects-gcc-14-1' }),
  };

  test("each leg's newest, of whichever run has it", async () => {
    expect(await objects(two)).toEqual({ tsan: 9, 'gcc-14-1': 8 });
    const byHand = { GITHUB_EVENT_NAME: 'workflow_dispatch', GITHUB_REF: 'refs/heads/feat/x' };
    expect(await objects(two, { ...byHand, GITHUB_HEAD_REF: '' })).toEqual({
      tsan: 9,
      'gcc-14-1': 8,
    });
  });

  test("one that is gone, and a fork's branch of the same name: not taken", async () => {
    const gone = { name: 'objects-tsan', expired: true };
    expect(await objects({ ...two, ...kept(9, gone) })).toEqual({ tsan: 8, 'gcc-14-1': 8 });
    const fork = { [ofBranch]: { workflow_runs: [ran(9, 'x/r'), ran(8)] } };
    expect(await objects({ ...two, ...fork })).toEqual({ tsan: 8, 'gcc-14-1': 8 });
  });

  test("a fork's pull request, and main, take none; no answer is none", async () => {
    expect(await objects(two, { LOL_HEAD_REPO: 'x/r' })).toEqual({});
    for (const GITHUB_EVENT_NAME of ['push', 'schedule', 'workflow_dispatch'])
      expect(await objects(two, { GITHUB_EVENT_NAME, GITHUB_REF: 'refs/heads/main' })).toEqual({});
    expect(await objects({})).toEqual({});
  });
});

test('warm: the legs with a cache that a taken verdict left out, else none', () => {
  const every = everyLeg(
    ['clang-19', 'clang-19-e2e', 'bench', 'tidy-1'].map((name) => ({ ...legs[0], name }) as Leg),
    'x',
  );
  const taken = outputLines(every, others, { taken: 'https://run/1', warm: true });
  expect(names(taken)).toEqual({ legs: ['clang-19', 'tidy-1'], web: [], macos: [] });
  const gcc = everyLeg(named('gcc-14-1'), 'x');
  expect(names(outputLines(gcc, others, { taken: 'https://run/1', warm: true }))).toEqual({
    legs: ['gcc-14-1'],
    web: [],
    macos: ['1', '2'],
  });
  // ci.yml builds on main itself.
  expect(names(outputLines(every, others, { warm: true }))['legs']).toEqual([]);
});
