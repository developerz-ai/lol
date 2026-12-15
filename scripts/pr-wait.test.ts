import { describe, expect, test } from 'bun:test';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { type Deps, type Listen, requiredChecks, waitPr } from './pr-wait';

const head = 'd'.repeat(40);
const review = (h: string, major = 0): string =>
  `<!-- dz-reviewed-head: ${h} -->\n**Verdict: Commented.**\nCritical 0 · Major ${major} · Minor 0 · Nit 0`;

interface World {
  checks: { name: string; bucket: string; link: string }[];
  reviews: { user: { login: string }; body: string }[];
  threads: { id: string; isResolved: boolean; path: string; line: number; comments: number }[];
  jobs: { databaseId: number; name: string; conclusion: string; steps: unknown[] }[];
  log: string;
}

const world = (over: Partial<World> = {}): World => ({
  checks: [
    { name: 'check', bucket: 'pass', link: 'https://github.com/o/r/actions/runs/5/job/6' },
    { name: 'developerz.ai review', bucket: 'pass', link: 'https://www.example.com' },
  ],
  reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review(head) }],
  threads: [],
  jobs: [],
  log: '',
  ...over,
});

function deps(w: World, listen?: Listen): { deps: Deps; out: string[]; listens: number[] } {
  const out: string[] = [];
  const listens: number[] = [];
  let clock = 0;
  const fake = fakeRunner((argv) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh pr view')) {
      return {
        stdout: JSON.stringify({
          number: 7,
          url: 'https://github.com/o/r/pull/7',
          headRefOid: head,
          headRefName: 'feat/x',
          state: 'OPEN',
          mergeable: 'MERGEABLE',
        }),
      };
    }
    if (cmd.startsWith('gh pr checks'))
      return {
        code: w.checks.some((c) => c.bucket === 'pending') ? 8 : 0,
        stdout: JSON.stringify(w.checks),
      };
    if (cmd.startsWith('gh api repos/')) return { stdout: JSON.stringify(w.reviews) };
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql'))
      return { stdout: w.threads.map((t) => JSON.stringify({ ...t })).join('\n') };
    if (cmd.startsWith('gh run view 5 --json')) return { stdout: JSON.stringify({ jobs: w.jobs }) };
    if (cmd.startsWith('gh run view 5 --job')) return { stdout: w.log };
    return undefined;
  });
  const timeoutListen: Listen = (_url, seconds) => {
    listens.push(seconds);
    clock += seconds * 1000;
    return { attached: Promise.resolve(), done: Promise.resolve(8), stop: () => undefined };
  };
  return {
    deps: {
      gh: new Gh(fake.run),
      listen: listen ?? timeoutListen,
      now: () => clock,
      sleep: async (ms) => {
        clock += ms;
      },
      write: (t) => out.push(t),
      required: ['check'],
      requireDz: false,
    },
    out,
    listens,
  };
}

describe('waitPr: failures first', () => {
  test('a failed check is failing at once, with the deduped error lines of its job', async () => {
    const w = world({
      checks: [
        { name: 'check', bucket: 'fail', link: 'https://github.com/o/r/actions/runs/5/job/6' },
      ],
      jobs: [{ databaseId: 6, name: 'bin/check (gcc-14)', conclusion: 'failure', steps: [{}] }],
      log: [
        'build\tstep\t2026-12-15T02:00:00.0000000Z src/a.cpp:1:2: error: boom',
        'build\tstep\t2026-12-15T02:00:01.0000000Z src/a.cpp:1:2: error: boom',
        'build\tstep\t2026-12-15T02:00:02.0000000Z unrelated chatter',
      ].join('\n'),
    });
    const d = deps(w);
    expect(await waitPr(d.deps, 7, 60_000)).toBe(1);
    const text = d.out.join('');
    expect(text).toContain('#7 feat/x at ddddddddd: failing');
    expect(text.match(/error: boom/g)).toHaveLength(1);
    expect(text).not.toContain('unrelated chatter');
    expect(d.listens).toEqual([]);
  });

  test('failed jobs that never ran are infra', async () => {
    const w = world({
      checks: [
        { name: 'check', bucket: 'fail', link: 'https://github.com/o/r/actions/runs/5/job/6' },
      ],
      jobs: [{ databaseId: 6, name: 'x', conclusion: 'failure', steps: [] }],
    });
    const d = deps(w);
    expect(await waitPr(d.deps, 7, 60_000)).toBe(1);
    expect(d.out.join('')).toContain(': infra');
  });

  test('major findings or an unresolved thread are threads', async () => {
    const d1 = deps(
      world({ reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review(head, 2) }] }),
    );
    expect(await waitPr(d1.deps, 7, 60_000)).toBe(1);
    expect(d1.out.join('')).toContain(': threads');
    const d2 = deps(
      world({ threads: [{ id: 'T', isResolved: false, path: 'a', line: 1, comments: 1 }] }),
    );
    expect(await waitPr(d2.deps, 7, 60_000)).toBe(1);
    expect(d2.out.join('')).toContain('unresolved threads: 1');
  });

  test('a review of an older head waits on events, then times out with 2', async () => {
    const d = deps(
      world({ reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review('e'.repeat(40)) }] }),
    );
    expect(await waitPr(d.deps, 7, 600_000)).toBe(2);
    expect(d.listens).toEqual([300, 300]);
    expect(d.out.join('')).toContain('timed out, still pending');
    expect(d.out.join('')).toContain('an older head eeeeeeeee');
  });

  test('no event stream: a slow jittered read, not a busy loop', async () => {
    const broken: Listen = () => ({
      attached: Promise.resolve(),
      done: Promise.resolve(1),
      stop: () => undefined,
    });
    const d = deps(world({ checks: [{ name: 'check', bucket: 'pending', link: '' }] }), broken);
    expect(await waitPr(d.deps, 7, 120_000)).toBe(2);
    expect(d.out.join('')).toContain('gh event listen is unavailable');
  });
});

test('a look-alike reviewer login is not developerz.ai', async () => {
  const d = deps(
    world({ reviews: [{ user: { login: 'developerz-ai-fake' }, body: review(head) }] }),
  );
  // Its check still marks developerz.ai as taking part, so without its own review this waits.
  expect(await waitPr(d.deps, 7, 1000)).toBe(2);
  expect(d.out.join('')).toContain('developerz.ai: no review');
});

describe('waitPr: green', () => {
  test('green prints the merge pinned to the verified head', async () => {
    const d = deps(world());
    expect(await waitPr(d.deps, 7, 60_000)).toBe(0);
    expect(d.out.join('')).toContain(`--match-head-commit ${head}`);
  });

  test('pending, then an event lands the green state: one listen, no poll', async () => {
    const w = world({ checks: [{ name: 'check', bucket: 'pending', link: '' }] });
    let listens = 0;
    const listen: Listen = () => {
      listens += 1;
      return {
        attached: Promise.resolve(),
        done: (async () => {
          w.checks = world().checks;
          return 0;
        })(),
        stop: () => undefined,
      };
    };
    const d = deps(w, listen);
    expect(await waitPr(d.deps, 7, 600_000)).toBe(0);
    expect(listens).toBe(1);
  });
});

test('requiredChecks reads the maintainer config list', () => {
  expect(
    requiredChecks('pr:\n  required_checks:\n    - "check"\n    - lint\n  auto_merge: true\n'),
  ).toEqual(['check', 'lint']);
  expect(requiredChecks('pr:\n  auto_merge: true\n')).toEqual([]);
});
