import { describe, expect, test } from 'bun:test';
import { ScriptExit } from './lib/exit';
import { fakeRunner, line, reviewLines } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { basePolicy, type Deps, type Listen, remaining, requiredChecks, waitPr } from './pr-wait';

const head = 'd'.repeat(40);
const minute = (): number => 60_000;
const review = (h: string, major = 0): string =>
  `<!-- dz-reviewed-head: ${h} -->\n**Verdict: Commented.**\nCritical 0 · Major ${major} · Minor 0 · Nit 0`;

interface World {
  head: string;
  checks: { name: string; bucket: string; link: string }[];
  reviews: { user: { login: string }; body: string }[];
  threads: { id: string; isResolved: boolean; path: string; line: number; comments: number }[];
  jobs: { databaseId: number; name: string; conclusion: string; steps: unknown[] }[];
}

const world = (over: Partial<World> = {}): World => ({
  head,
  checks: [
    { name: 'check', bucket: 'pass', link: 'https://github.com/o/r/actions/runs/5/job/6' },
    { name: 'developerz.ai review', bucket: 'pass', link: 'https://www.example.com' },
  ],
  reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review(head) }],
  threads: [],
  jobs: [],
  ...over,
});

function deps(
  w: World,
  listen?: Listen,
): {
  deps: Deps;
  out: string[];
  listens: number[];
  calls: (readonly string[])[];
  run: ReturnType<typeof fakeRunner>['run'];
} {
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
          headRefOid: w.head,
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
    if (cmd.startsWith('gh api --paginate repos/')) return { stdout: reviewLines(w.reviews) };
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql'))
      return { stdout: w.threads.map((t) => JSON.stringify({ ...t })).join('\n') };
    if (cmd.startsWith('gh run view 5 --json')) return { stdout: JSON.stringify({ jobs: w.jobs }) };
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
    calls: fake.calls,
    run: fake.run,
  };
}

describe('waitPr: failures first', () => {
  test('a failed check is failing at once, and ends with the bin/ci-failures line', async () => {
    const w = world({
      checks: [
        { name: 'check', bucket: 'fail', link: 'https://github.com/o/r/actions/runs/5/job/6' },
      ],
      jobs: [{ databaseId: 6, name: 'bin/check (gcc-14)', conclusion: 'failure', steps: [{}] }],
    });
    const d = deps(w);
    expect(await waitPr(d.deps, 7, 60_000)).toBe(1);
    const text = d.out.join('');
    expect(text).toContain('#7 feat/x at ddddddddd: failing');
    expect(text.endsWith('  next: bin/ci-failures 7\n')).toBe(true);
    // The logs are bin/ci-failures' to read: pr-wait downloads none.
    expect(d.calls.some((c) => c.includes('--log-failed'))).toBe(false);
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
    expect(d.out.join('')).toContain('  next: bin/ci-failures 7\n');
    expect(d.out.join('')).not.toContain('--rerun-infra');
  });

  test('major findings or an unresolved thread are threads', async () => {
    const d1 = deps(
      world({ reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review(head, 2) }] }),
    );
    expect(await waitPr(d1.deps, 7, 60_000)).toBe(1);
    expect(d1.out.join('')).toContain(': threads');
    // The reviewer's counts on this head, the open threads and the exact next commands.
    expect(d1.out.join('')).toContain(
      'developerz.ai: Commented. on this head; Critical 0 · Major 2 · Minor 0 · Nit 0\n  unresolved threads: 0\n  next: bin/pr-threads 7 --split <rules.json> (it prints the round directory and the bin/pr-reply line that posts the answers)\n',
    );
    const d2 = deps(
      world({ threads: [{ id: 'T', isResolved: false, path: 'a', line: 1, comments: 1 }] }),
    );
    expect(await waitPr(d2.deps, 7, 60_000)).toBe(1);
    expect(d2.out.join('')).toContain(
      'unresolved threads: 1 (bin/pr-threads 7)\n  next: bin/pr-threads 7',
    );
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

  test('a push late in the wait starts the 15 minutes without a check again', async () => {
    const w = world({ checks: [{ name: 'check', bucket: 'pending', link: '' }] });
    let minutes = 0;
    const listen: Listen = () => {
      minutes += 5;
      // 20 minutes in, a push: the new head has no check registered yet.
      if (minutes === 20) {
        w.head = 'e'.repeat(40);
        w.checks = [];
      }
      return { attached: Promise.resolve(), done: Promise.resolve(8), stop: () => undefined };
    };
    const d = deps(w, listen);
    expect(await waitPr({ ...d.deps, now: () => minutes * 60_000 }, 7, 3_600_000)).toBe(1);
    expect(d.out.join('')).toContain('at eeeeeeeee: stalled');
    expect(minutes).toBe(35);
  });

  // [minute of the read, head it sees]: the read at that minute, and every later one until the next.
  const stallMinute = async (heads: readonly (readonly [number, string])[]): Promise<number> => {
    let reads = 0;
    let minute = 0;
    const w: World = {
      ...world({ checks: [], reviews: [] }),
      get head() {
        const [at, seen] = heads[Math.min(reads, heads.length - 1)] as readonly [number, string];
        reads += 1;
        minute = Math.max(minute, at);
        return seen.repeat(40);
      },
    };
    const listen: Listen = () => {
      minute += 1;
      return { attached: Promise.resolve(), done: Promise.resolve(8), stop: () => undefined };
    };
    const d = deps(w, listen);
    expect(await waitPr({ ...d.deps, now: () => minute * 60_000 }, 7, 3_600_000)).toBe(1);
    expect(d.out.join('')).toContain(': stalled');
    return minute;
  };

  test('a push seen only by the second read of the first status counts from then', async () => {
    expect(
      await stallMinute([
        [0, 'a'],
        [5, 'b'],
      ]),
    ).toBe(20);
  });

  test('a push undone by the retry still starts the count again', async () => {
    expect(
      await stallMinute([
        [0, 'a'],
        [0, 'a'],
        [14, 'a'],
        [14, 'b'],
        [14, 'a'],
      ]),
    ).toBe(29);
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

describe('waitPr: a head that brings nothing but main', () => {
  const [first, second] = ['a'.repeat(40), 'b'.repeat(40)];
  const dz = (sha: string, state: string, text: string) => ({
    user: { login: 'developerz-ai[bot]' },
    state,
    body: `<!-- dz-reviewed-head: ${sha} -->\n\n${text}`,
  });
  const none = 'No blocking problems found.';
  const stands = (since: string): string =>
    `${none}\n\nNo new change to review: since \`${since.slice(0, 12)}\` was reviewed, nothing was written here that the base branch did not bring, so that review's verdict stands for this head. CI on this head covers how the change works with the base branch.`;

  test.each([
    [
      'the approval it names',
      [dz(first, 'APPROVED', none), dz(head, 'COMMENTED', stands(first))],
      0,
    ],
    [
      'main came in twice',
      [
        dz(first, 'APPROVED', none),
        dz(second, 'COMMENTED', stands(first)),
        dz(head, 'COMMENTED', stands(second)),
      ],
      0,
    ],
    [
      'what it names asked for changes',
      [dz(first, 'CHANGES_REQUESTED', 'x'), dz(head, 'COMMENTED', stands(first))],
      1,
    ],
    [
      'what it names is not there',
      [dz(second, 'APPROVED', none), dz(head, 'COMMENTED', stands(first))],
      1,
    ],
    ['it names itself', [dz(head, 'COMMENTED', stands(head))], 1],
    ['it only comments', [dz(first, 'APPROVED', none), dz(head, 'COMMENTED', none)], 1],
    [
      'a quote of the sentence',
      [dz(first, 'APPROVED', none), dz(head, 'COMMENTED', `> ${stands(first).split('\n\n')[1]}`)],
      1,
    ],
    [
      'it asks for changes, whatever it says',
      [dz(first, 'APPROVED', none), dz(head, 'CHANGES_REQUESTED', stands(first))],
      1,
    ],
  ])('%s', async (_name, reviews, code) => {
    expect(await waitPr(deps(world({ reviews })).deps, 7, 1000)).toBe(code);
  });
});

describe('waitPr: green', () => {
  test('green prints bin/pr-merge, never a raw gh pr merge', async () => {
    const d = deps(world());
    expect(await waitPr(d.deps, 7, 60_000)).toBe(0);
    expect(d.out.join('')).toContain('  merge: bin/pr-merge 7\n');
    expect(d.out.join('')).not.toContain('gh pr merge');
  });

  test('pending, then events until one lands the green state: one read an event, no poll', async () => {
    const w = world({ checks: [{ name: 'check', bucket: 'pending', link: '' }] });
    // Each event arrives only when the test fires it: green must wait for it.
    const fires: ((code: number) => void)[] = [];
    const listen: Listen = () => {
      const { promise: done, resolve } = Promise.withResolvers<number>();
      fires.push(resolve);
      return { attached: Promise.resolve(), done, stop: () => resolve(0) };
    };
    const d = deps(w, listen);
    const reads = (): number => d.calls.filter((c) => line(c).startsWith('gh pr checks')).length;
    let settled = false;
    const result = waitPr(d.deps, 7, 600_000).finally(() => {
      settled = true;
    });
    // The first read may find a verdict at once; the second is after the stream is attached.
    for (let events = 0; events < 3; events += 1) {
      while (reads() < 2 + events) await Bun.sleep(1);
      await Bun.sleep(5);
      expect({ settled, reads: reads(), listens: fires.length }).toEqual({
        settled: false,
        reads: 2 + events,
        listens: 1 + events,
      });
      if (events === 2) w.checks = world().checks;
      fires[events]?.(0);
    }
    expect(await result).toBe(0);
    expect(reads()).toBe(5);
  });
});

describe('waitPr: bounded and consistent', () => {
  test('a gh call that hangs past the budget ends with 2, given only the remaining budget', async () => {
    const limits: number[] = [];
    const hung = fakeRunner((_argv, o) => {
      limits.push(o.timeoutMs ?? Number.POSITIVE_INFINITY);
      return { timedOut: true, code: 124 };
    });
    const d = deps(world());
    // As the CLI wires it: a 1 s budget, 400 ms of it already spent.
    const gh = new Gh(hung.run, process.cwd(), () => remaining(1000, 1000, 1400));
    const error = (await waitPr({ ...d.deps, gh }, 7, 1000).catch((e: unknown) => e)) as ScriptExit;
    expect(error.code).toBe(2);
    expect(error.message).toContain('timed out');
    expect(limits).toEqual([600]);
  });

  test('the review policy comes from the default branch on GitHub; a failed read is an error', async () => {
    const answer = (code: number, stdout: string, stderr = '') =>
      fakeRunner(() => ({ code, stdout, stderr })).run;
    expect(await basePolicy('.', minute, undefined, answer(0, 'pr:\n'))).toBe('pr:\n');
    // Another repo may have no policy; lol's own always has one, so a 404 there is red, not "none".
    const missing = answer(1, '', 'gh: Not Found (HTTP 404)');
    expect(await basePolicy('.', minute, 'acme/app', missing)).toBeUndefined();
    const own = (await basePolicy('.', minute, undefined, missing).catch(
      (e: unknown) => e,
    )) as ScriptExit;
    expect(own).toBeInstanceOf(ScriptExit);
    expect(own.code).toBe(1);
    const error = (await basePolicy('.', minute, undefined, answer(1, '', 'HTTP 502')).catch(
      (e: unknown) => e,
    )) as ScriptExit;
    expect(error).toBeInstanceOf(ScriptExit);
  });

  test('--repo: the policy and every gh call of the wait go to that repo', async () => {
    const seen = fakeRunner((argv) =>
      line(argv).startsWith('gh api') ? { stdout: 'pr:\n' } : undefined,
    );
    await basePolicy('.', minute, 'acme/app', seen.run);
    expect(seen.calls[0]).toContain('repos/acme/app/contents/.dz/maintainer/maintainer.yml');
    const d = deps(world());
    const calls: string[] = [];
    const gh = new Gh(
      async (argv, o) => {
        calls.push(line(argv));
        return d.run(
          argv.map((a) => a.replace('repos/acme/app/', 'repos/{owner}/{repo}/')),
          o,
        );
      },
      process.cwd(),
      undefined,
      'acme/app',
    );
    expect(await waitPr({ ...d.deps, gh }, 7, 60_000)).toBe(0);
    expect(
      calls.filter((c) => c.startsWith('gh pr ')).every((c) => c.endsWith(' --repo acme/app')),
    ).toBe(true);
    expect(calls.some((c) => c.includes('repos/acme/app/pulls/7/reviews'))).toBe(true);
    expect(calls.some((c) => c.startsWith('gh repo view'))).toBe(false);
    expect(calls.some((c) => c.includes('owner=acme') && c.includes('name=app'))).toBe(true);
  });

  test('--repo: every command printed for a next step names that repo, whatever the verdict', async () => {
    const fail = {
      name: 'check',
      bucket: 'fail',
      link: 'https://github.com/o/r/actions/runs/5/job/6',
    };
    const verdicts: [string, Partial<World>][] = [
      ['green', {}],
      ['threads', { reviews: [{ user: { login: 'developerz-ai[bot]' }, body: review(head, 2) }] }],
      [
        'failing',
        {
          checks: [fail],
          jobs: [{ databaseId: 6, name: 'x', conclusion: 'failure', steps: [{}] }],
        },
      ],
      [
        'infra',
        { checks: [fail], jobs: [{ databaseId: 6, name: 'x', conclusion: 'failure', steps: [] }] },
      ],
    ];
    for (const [verdict, over] of verdicts) {
      const d = deps(world(over));
      await waitPr({ ...d.deps, repo: 'acme/app' }, 7, 60_000);
      const text = d.out.join('');
      expect(text).toContain(`: ${verdict}\n`);
      const commands = [...text.matchAll(/bin\/[a-z-]+ 7\b[^,\n]*/g)].map((m) => m[0]);
      expect(commands.length).toBeGreaterThan(0);
      for (const c of commands) expect(c).toContain('7 --repo acme/app');
    }
  });

  test("a push between the reads never pairs one head with another head's review", async () => {
    let views = 0;
    const moving = fakeRunner((argv) => {
      const cmd = line(argv);
      if (cmd.startsWith('gh pr view')) {
        views += 1;
        return {
          stdout: JSON.stringify({
            number: 7,
            url: 'u',
            headRefOid: String(views).repeat(40),
            headRefName: 'feat/x',
            state: 'OPEN',
            mergeable: 'MERGEABLE',
          }),
        };
      }
      if (cmd.startsWith('gh pr checks')) return { stdout: JSON.stringify(world().checks) };
      if (cmd.startsWith('gh api --paginate repos/'))
        return { stdout: reviewLines(world().reviews) };
      if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
      if (cmd.startsWith('gh api graphql')) return { stdout: '' };
      return undefined;
    });
    const d = deps(world());
    expect(await waitPr({ ...d.deps, gh: new Gh(moving.run) }, 7, 0)).toBe(2);
  });
});

test('requiredChecks reads the maintainer config list', () => {
  expect(
    requiredChecks('pr:\n  required_checks:\n    - "check"\n    - lint\n  auto_merge: true\n'),
  ).toEqual(['check', 'lint']);
  expect(requiredChecks('pr:\n  auto_merge: true\n')).toEqual([]);
  expect(requiredChecks('pr:\n  required_checks: [check, "lint"]\n')).toEqual(['check', 'lint']);
  expect(() => requiredChecks('pr: [unclosed\n')).toThrow('not valid YAML');
  expect(() => requiredChecks('pr:\n  required_checks: check\n')).toThrow('not a list');
});
