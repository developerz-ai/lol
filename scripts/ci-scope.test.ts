import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { outputLines, scopeHere, takenVerdict } from './ci-scope';
import { everyLeg } from './lib/ci-scope';
import { fakeRunner, line } from './lib/fake-runner';
import type { Leg } from './lib/workflow';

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

const legs: Leg[] = [
  {
    name: 'lint',
    cc: 'c',
    cxx: 'c++',
    args: ['--only', 'public-tree,scripts'],
    shard: '1/1',
    nightly: false,
  },
  { name: 'gcc-14', cc: 'g', cxx: 'g++', args: ['--only', 'asan'], shard: '1/1', nightly: false },
];

test('an error of its own runs every leg (fails closed), and says so', async () => {
  const { run } = fakeRunner(() => {
    throw new Error('git exploded');
  });
  const scope = await scopeHere(run, join(import.meta.dir, '..'), legs, {
    GITHUB_EVENT_NAME: 'pull_request',
  });
  expect(scope.legs.every((c) => c.runs)).toBe(true);
  expect(scope.why).toContain('scope failed (git exploded)');
});

test('stdout is exactly the three output lines', () => {
  expect(outputLines(everyLeg(legs, 'x'), undefined)).toBe(
    'legs=[{"name":"lint","cc":"c","cxx":"c++","args":"--only public-tree,scripts","shard":"1/1"},' +
      '{"name":"gcc-14","cc":"g","cxx":"g++","args":"--only asan","shard":"1/1"}]\nwhy=x: every leg\ntaken=\n',
  );
  // Taken: the build legs' verdict, never the lint leg's (main's public-tree scan has the
  // private-word list a fork PR's run lacks).
  expect(outputLines(everyLeg(legs, 'x'), 'https://run/1')).toBe(
    'legs=[{"name":"lint","cc":"c","cxx":"c++","args":"--only public-tree,scripts","shard":"1/1"}]\n' +
      "why=this tree is the one its PR's green run graded: lint only\ntaken=https://run/1\n",
  );
});

test('warm: the legs with a cache that a taken verdict left out, else none', () => {
  const every = everyLeg(
    ['lint', 'clang-19', 'bench', 'tidy-1'].map((name) => ({ ...legs[0], name }) as Leg),
    'x',
  );
  const names = (out: string) =>
    (JSON.parse(/^legs=(.*)$/m.exec(out)?.[1] ?? '') as { name: string }[]).map((l) => l.name);
  expect(names(outputLines(every, 'https://run/1', true))).toEqual(['clang-19', 'tidy-1']);
  expect(names(outputLines(every, undefined, true))).toEqual([]); // ci.yml builds on main itself
});
