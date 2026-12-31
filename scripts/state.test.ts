// bin/state on a made-up project: what each part says, what is read once, what a silence costs.

import { afterEach, describe, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import type { Runner } from './lib/exec';
import { type FakeReply, fakeRunner, line } from './lib/fake-runner';
import { Gh, type RunRow } from './lib/gh';
import {
  type Answer,
  ago,
  type Deps,
  flaky,
  gated,
  passedSince,
  RedJobs,
  redAttempts,
  state,
} from './state';

const NOW = Date.parse('2026-12-28T04:00:00Z');
const hoursAgo = (h: number): string => new Date(NOW - h * 3_600_000).toISOString();
const sha = (c: string): string => c.repeat(40);

const row = (id: string, over: Partial<RunRow> = {}): RunRow => ({
  id,
  workflowId: '1',
  workflow: 'ci',
  path: '.github/workflows/ci.yml',
  attempt: 1,
  status: 'completed',
  conclusion: 'success',
  event: 'pull_request',
  branch: `feat/${id}`,
  head: sha('b'),
  at: hoursAgo(5),
  startedAt: over.at ?? hoursAgo(5),
  ...over,
});

const dirs: string[] = [];
afterEach(() => {
  for (const d of dirs.splice(0)) rmSync(d, { recursive: true, force: true });
});

const jsonLines = (all: readonly unknown[]): FakeReply => ({
  stdout: all.map((v) => JSON.stringify(v)).join('\n'),
});

const red = (name: string): string =>
  `The following tests FAILED:\n\t12 - ${name} (Failed) ui\nErrors while running CTest\n`;

interface World {
  readonly tip?: readonly RunRow[];
  readonly nightly?: readonly RunRow[];
  readonly ci?: readonly RunRow[];
  /** main's runs started by hand. */
  readonly byHand?: readonly RunRow[];
  /** `<run>-<attempt>` → its jobs, name → conclusion; without it one that failed and two more. */
  readonly jobs?: Readonly<Record<string, Readonly<Record<string, string>>>>;
  /** Heads of runs that lack the nightly's commit. */
  readonly lacking?: readonly string[];
  /** What the clone says of a test. */
  readonly changed?: Deps['changedSince'];
  /** `<run>-<attempt>` → the log of its one red job; undefined: GitHub has it no more. */
  readonly logs?: Readonly<Record<string, string | undefined>>;
  readonly prs?: readonly { number: number; title: string; createdAt: string }[];
  readonly web?: Answer;
  /** Calls that fail, by a part of their command line. */
  readonly down?: RegExp;
}

function world(w: World, file?: string) {
  const dir = mkdtempSync(join(tmpdir(), 'state-test-'));
  dirs.push(dir);
  const kept = file ?? join(dir, 'state/red-jobs.json');
  const issue = { number: 3, title: 'It \x1b[2Jhangs', createdAt: hoursAgo(50) };
  const fake = fakeRunner((argv): FakeReply | undefined => {
    const cmd = line(argv);
    if (w.down?.test(cmd) === true) return { code: 1, stderr: 'error connecting to github\n' };
    if (cmd.includes('&path=web'))
      return jsonLines([{ sha: sha('a'), title: 'feat(web): a page', at: hoursAgo(30) }]);
    if (cmd.includes('/commits?sha=main'))
      return jsonLines([{ sha: sha('b'), title: 'fix: a thing (#9)', at: hoursAgo(5) }]);
    if (cmd.includes('/actions/runs?head_sha=')) return jsonLines(w.tip ?? [row('1')]);
    if (cmd.includes('ci.yml/runs?event=schedule')) return jsonLines(w.nightly ?? []);
    if (cmd.includes('ci.yml/runs?event=workflow_dispatch&branch=main&'))
      return jsonLines(w.byHand ?? []);
    if (cmd.includes('ci.yml/runs?per_page=')) return jsonLines(w.ci ?? [row('1')]);
    const jobs = /runs\/(\d+)\/attempts\/(\d+)\/jobs/.exec(cmd);
    if (jobs !== null) {
      const all = w.jobs?.[`${jobs[1]}-${jobs[2]}`] ?? {
        macos: 'failure',
        check: 'failure', // the sum of the others: its log is never read
        lint: 'success',
      };
      return jsonLines(
        Object.entries(all).map(([name, conclusion]) => ({
          id: name === 'macos' ? `${jobs[1]}00${jobs[2]}` : '0',
          name,
          status: 'completed',
          conclusion,
          steps: [],
        })),
      );
    }
    const log = /actions\/jobs\/(\d+)00(\d+)\/logs/.exec(cmd);
    if (log !== null) {
      const text = w.logs?.[`${log[1]}-${log[2]}`];
      return text === undefined
        ? { code: 1, stderr: 'gh: Not Found (HTTP 404)' }
        : { stdout: text };
    }
    if (cmd.startsWith('gh pr list')) return { stdout: JSON.stringify(w.prs ?? []) };
    if (cmd.startsWith('gh issue list')) return { stdout: JSON.stringify([issue]) };
    if (cmd.includes('/releases/latest'))
      return { stdout: JSON.stringify({ tagName: 'v1.0.0', publishedAt: hoursAgo(72) }) };
    if (cmd.includes('/compare/main...v1.0.0')) return { stdout: '2\n' };
    const since = new RegExp(`/compare/${sha('b')}\\.\\.\\.(\\w+)`).exec(cmd);
    if (since !== null) return { stdout: w.lacking?.includes(since[1] ?? '') ? '1\n' : '0\n' };
    if (cmd.includes(`/compare/${sha('a')}...`)) return { stdout: '4\n' };
    if (cmd.startsWith('gh pr view 7'))
      return {
        stdout: JSON.stringify({
          number: 7,
          url: 'u',
          headRefOid: sha('c'),
          headRefName: 'feat/x',
          baseRefName: 'main',
          state: 'OPEN',
          mergeable: 'CONFLICTING',
        }),
      };
    if (cmd.startsWith('gh pr checks 7')) return { stdout: '[]' };
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.includes('/pulls/7/reviews') || cmd.includes('graphql')) return { stdout: '' };
    return undefined;
  });
  const gh = new Gh(fake.run, '.');
  const out: string[] = [];
  const deps: Deps = {
    gh,
    red: new RedJobs(gh, kept),
    policy: async () => 'pr: { required_checks: [check] }',
    changedSince: w.changed ?? (async () => undefined),
    get: async (url) => {
      if (w.down?.test(url) === true) throw new Error('Unable to connect');
      if (url.endsWith('/healthz')) return { status: 200, build: '', text: 'ok\n' };
      return w.web ?? { status: 200, build: sha('a'), text: '' };
    },
    relay: 'https://relay.example/healthz',
    now: () => NOW,
    write: (t) => out.push(t),
  };
  return { deps, kept, calls: fake.calls, text: () => out.join('') };
}

const nightlyRow = (id: string, h: number, conclusion: string): RunRow =>
  row(id, { event: 'schedule', branch: 'main', at: hoursAgo(h), conclusion });

test('one screen: each part, and the command that goes on where one is wanted', async () => {
  const nights = [nightlyRow('30', 1, 'failure'), nightlyRow('20', 25, 'failure')];
  const w = world({
    tip: [
      nights[0] as RunRow, // the nightly ran on main's tip too: its verdict is not the push's
      row('5', { event: 'push', branch: 'main' }),
      row('6', {
        event: 'push',
        branch: 'main',
        workflowId: '2',
        workflow: 'pages',
        path: 'p.yml',
        conclusion: 'failure',
      }),
    ],
    nightly: [...nights, nightlyRow('10', 49, 'success')],
    ci: [nights[0] as RunRow, row('8', { conclusion: 'failure', branch: 'feat/own' })],
    logs: { '30-1': red('ui: it blinks'), '8-1': red('ui: its own') },
    prs: [{ number: 7, title: 'feat: x', createdAt: hoursAgo(2) }],
  });
  expect(await state(w.deps)).toBe(0);
  expect(w.text().split('\n')).toEqual([
    'main     bbbbbbb fix: a thing (#9) · 5h ago · ci green',
    '         pages failure → bin/ci-failures --run 6',
    'nightly  failure, night 2 in a row, 60m ago, at bbbbbbb → bin/ci-failures --run 30',
    '           macos: ui: it blinks',
    'prs      #7 feat: x: unmergeable (conflicts with the base) → gh pr checkout 7',
    'issues   #3 It hangs · 2d',
    'release  v1.0.0, 3d ago · main is 2 commit(s) ahead',
    'web      runs aaaaaaa, with the last change of web/ (aaaaaaa feat(web): a page · 30h ago)',
    'relay    ok',
    'flaky    1 in 2 runs of ci in 5h',
    '           1x ui: it blinks (last: macos, main, 60m ago) → bin/ci-failures --run 30',
    '',
  ]);
});

test('production behind main, a site that names no build, a nightly GitHub forgot', async () => {
  const build = (b: string, status = 200): Answer => ({ status, build: b, text: '' });
  const old = world({ web: build(sha('d')), nightly: [nightlyRow('9', 40, 'success')] });
  await state(old.deps);
  expect(old.text()).toContain('web      runs ddddddd, without the last change of web/ (aaaaaaa');
  expect(old.text()).toContain(
    'nightly  green, 40h ago, at bbbbbbb\n         no nightly since → gh workf',
  );
  const none = world({ web: build('', 502) });
  await state(none.deps);
  expect(none.text()).toContain('answers 502 and names no build → curl -I https://');
  expect(none.text()).toContain('nightly  none yet');
});

describe('a red nightly, and what ran since', () => {
  const red4 = nightlyRow('30', 9, 'failure');
  const byHand = (id: string, h: number, over: Partial<RunRow> = {}): RunRow =>
    row(id, {
      event: 'workflow_dispatch',
      branch: 'main',
      at: hoursAgo(h),
      head: sha('e'),
      ...over,
    });
  const all = { macos: 'success', check: 'success', lint: 'success', stop: 'skipped' };
  const nightlyOf = async (w: World, file?: string) => {
    const it = world({ nightly: [red4], logs: { '30-1': red('ui: it blinks') }, ...w }, file);
    await state(it.deps);
    const part = /^nightly .*\n(?: {9}.*\n)*/m.exec(it.text())?.[0] ?? '';
    return { ...it, lines: part.trimEnd().split('\n').slice(2) };
  };

  test('what says nothing of it: a run with fewer jobs, a skipped or cancelled one, another commit, an older run', async () => {
    const { macos: _, ...fewer } = all;
    const none: World[] = [
      { byHand: [byHand('41', 1)], jobs: { '41-1': fewer } },
      { byHand: [byHand('41', 1)], jobs: { '41-1': { ...all, macos: 'skipped' } } },
      {
        byHand: [byHand('41', 1, { conclusion: 'failure' })],
        jobs: { '41-1': { ...all, macos: 'cancelled', lint: 'failure' } },
      },
      // One that the nightly had to leave is wanted all the same.
      {
        byHand: [byHand('41', 1)],
        jobs: { '30-1': { ...all, macos: 'failure', fuzz: 'cancelled' }, '41-1': all },
      },
      { byHand: [byHand('41', 1)], jobs: { '41-1': all }, lacking: [sha('e')] },
      { byHand: [byHand('41', 10)], jobs: { '41-1': all } },
      // Of before the nightly was run again, and red again.
      {
        nightly: [{ ...red4, attempt: 2, startedAt: hoursAgo(1) }],
        byHand: [byHand('41', 2)],
        logs: { '30-2': red('ui: it blinks') },
        jobs: { '30-2': { ...all, macos: 'failure' }, '41-1': all },
      },
      { byHand: [byHand('41', 1, { conclusion: 'cancelled' })], jobs: { '41-1': all } },
      { byHand: [byHand('41', 1, { status: 'in_progress', conclusion: '' })] },
    ];
    for (const w of none) expect((await nightlyOf(w)).lines).toEqual([]);
  });

  test('an older run by hand that was run again since counts by its newest attempt', async () => {
    const again = byHand('41', 12, { attempt: 2, startedAt: hoursAgo(2) });
    const between = byHand('42', 5, { conclusion: 'failure' });
    const w = await nightlyOf({
      byHand: [between, again],
      jobs: { '41-2': all, '42-1': { ...all, lint: 'failure' } },
    });
    expect(w.lines).toEqual([
      expect.stringMatching(
        /passed since: a run of all its jobs, 2h ago, at eeeeeee, attempt 2 → /,
      ),
    ]);
  });

  test('GitHub does not say what ran since: that is said, and the verdict stands', async () => {
    const w = await nightlyOf({ down: /event=workflow_dispatch/ });
    expect(w.text()).toContain('nightly  failure, 9h ago, at bbbbbbb → bin/ci-failures --run 30\n');
    expect(w.lines).toHaveLength(1);
    expect(w.lines[0]).toStartWith('         passed since? not known: gh api');
  });

  test('the newest that had all its jobs, green or red; one with fewer hides none before it', async () => {
    const green = await nightlyOf({
      byHand: [byHand('42', 1), byHand('41', 2, { attempt: 2 }), byHand('40', 3)],
      jobs: { '42-1': { lint: 'success' }, '41-2': all, '40-1': all },
    });
    expect(green.lines).toEqual([
      '         passed since: a run of all its jobs, 2h ago, at eeeeeee, attempt 2 → gh run view 41',
    ]);
    const redAgain = await nightlyOf({
      byHand: [byHand('42', 1, { conclusion: 'failure' }), byHand('41', 2)],
      jobs: { '41-1': all },
    });
    expect(redAgain.lines).toEqual([
      '         red again since: a run of all its jobs, 60m ago, at eeeeeee → bin/ci-failures --run 42',
    ]);
  });

  test('two calls and the jobs, which are read once; none of them after a green nightly', async () => {
    const asks = (calls: readonly (readonly string[])[]): number =>
      calls.filter((c) => /event=workflow_dispatch|\/compare\/b|\/jobs\?/.test(line(c))).length;
    const w: World = { byHand: [byHand('41', 1)], jobs: { '41-1': all } };
    const first = await nightlyOf(w);
    const again = await nightlyOf(w, first.kept);
    expect(again.lines).toEqual(first.lines);
    expect([asks(first.calls), asks(again.calls)]).toEqual([4, 2]);
    const same = await nightlyOf({ ...w, byHand: [byHand('41', 1, { head: sha('b') })] });
    expect(asks(same.calls)).toBe(3);
    expect(asks((await nightlyOf({ ...w, nightly: [nightlyRow('30', 9, 'success')] })).calls)).toBe(
      0,
    );
  });

  test('ci.yml: a run by hand takes no inputs, so it cannot be told to leave jobs out', async () => {
    const ci = await Bun.file(join(import.meta.dir, '../.github/workflows/ci.yml')).text();
    expect(Bun.YAML.parse(ci)).toHaveProperty('on.workflow_dispatch', null);
  });
});

test('a nightly that has not ended is said, the first one too, and no other is asked for', async () => {
  const going = row('40', {
    event: 'schedule',
    branch: 'main',
    status: 'queued',
    conclusion: '',
    at: hoursAgo(0.05),
  });
  const first = world({ nightly: [going] });
  await state(first.deps);
  expect(first.text()).toContain('nightly  the newest is queued, for 3m → gh run watch 40\n');
  expect(first.text()).not.toContain('gh workflow run');
  const next = world({
    nightly: [{ ...going, status: 'in_progress' }, nightlyRow('9', 40, 'success')],
  });
  await state(next.deps);
  expect(next.text()).toContain(
    'nightly  green, 40h ago, at bbbbbbb\n         the newest is in progress, for 3m → gh run watch 40\n',
  );
});

test('what cannot be kept is said, and changes no verdict', async () => {
  const w = world({
    ci: [row('2', { conclusion: 'failure', event: 'push', branch: 'main' })],
    logs: { '2-1': red('ui: it blinks') },
  });
  // A file where the directory should be: refused to root too, as a read-only disk is.
  writeFileSync(join(dirname(dirname(w.kept)), 'state'), '');
  expect(await state(w.deps)).toBe(0);
  expect(w.text()).toContain('1x ui: it blinks');
  expect(w.text()).toMatch(/^cache {4}not kept, so the next call reads the logs again: E/m);
});

test('a source that does not answer is one line, and exit 0; none at all is 1', async () => {
  const some = world({ down: /releases|healthz/ });
  expect(await state(some.deps)).toBe(0);
  expect(some.text()).toMatch(
    /^release {2}no answer: gh api .*releases\/latest.*error connecting/m,
  );
  expect(some.text()).toContain('relay    no answer: Unable to connect\n');
  expect(some.text()).toContain('main     bbbbbbb');
  const unset = world({});
  await state({ ...unset.deps, relay: undefined });
  expect(unset.text()).not.toContain('relay');
  const all = world({ down: /./ });
  expect(await state(all.deps)).toBe(1);
  expect(all.text().trimEnd().split('\n')).toHaveLength(8);
});

test('the log of a finished run is read once; one that cannot be read is said and tried again', async () => {
  const ci = [
    row('2', { conclusion: 'failure', event: 'push', branch: 'main' }),
    row('3', { conclusion: 'failure' }),
  ];
  const logs = (calls: readonly (readonly string[])[]): number =>
    calls.filter((c) => /\/logs$/.test(line(c))).length;
  const first = world({ ci, logs: { '2-1': red('ui: it blinks') } });
  await state(first.deps);
  expect(first.text()).toContain('1x ui: it blinks');
  expect(first.text()).toContain('1 red run(s) not read: bin/state again tries them');
  const again = world({ ci, logs: { '3-1': red('ui: it blinks') } }, first.kept);
  await state(again.deps);
  expect(again.text()).toContain('2x ui: it blinks');
  expect([logs(first.calls), logs(again.calls)]).toEqual([2, 1]);
  // No list of runs is no reason to forget what was read.
  await state(world({ down: /actions/ }, first.kept).deps);
  const third = world({ ci }, first.kept);
  await state(third.deps);
  expect(logs(third.calls)).toBe(0);
});

describe('red now and then', () => {
  const at = (run: RunRow, test: string, attempt = run.attempt) => ({
    test,
    job: 'macos',
    run,
    attempt,
  });
  const names = (...reds: Parameters<typeof flaky>[0]): string[] =>
    flaky(reds).map((f) => `${f.times}x ${f.test} ${f.run.id}`);

  test('on main, on two branches, or green on the same commit; not two pushes of one branch', () => {
    const mine = { branch: 'feat/mine' };
    expect(
      names(
        at(row('1', mine), 'own work'),
        at(row('2', mine), 'own work'),
        at(row('3', { ...mine, attempt: 2, conclusion: 'failure' }), 'still red', 1),
        at(row('3', { ...mine, attempt: 2, conclusion: 'failure' }), 'still red'),
      ),
    ).toEqual([]);
    expect(names(at(row('4', { event: 'push', branch: 'main' }), 'on main'))).toHaveLength(1);
    // A fork's branch may have that name too.
    expect(names(at(row('4', { branch: 'main' }), "a fork's"))).toEqual([]);
    expect(names(at(row('5', { attempt: 2 }), 'then green', 1))).toEqual(['1x then green 5']);
  });

  test('the most often red first, with its newest run; another name is another test', () => {
    const old = row('6', { at: hoursAgo(9) });
    expect(
      names(
        at(row('5', { event: 'push', branch: 'main' }), 'once'),
        at(row('7'), 'a: twice, long'),
        at(old, 'a: twice, long'),
        at(old, 'a: twice, long'),
        at(row('8'), 'a: twice, lo ng'),
      ),
    ).toEqual(['2x a: twice, long 7', '1x once 5']);
  });

  // Failure first: six tests of macOS, all red in runs before the commit that mended them, stood there
  // for a day of green nights.
  test('not one that passed three full runs of other commits since', () => {
    const [last] = flaky([at(row('5', { event: 'push', branch: 'main', at: hoursAgo(9) }), 'x')]);
    const full = { event: 'workflow_dispatch', branch: 'main', head: sha('c'), at: hoursAgo(4) };
    const passed = (...third: Partial<RunRow>[]): boolean =>
      last !== undefined &&
      passedSince(last, [
        row('6', { ...full, event: 'schedule' }),
        row('7', full),
        ...third.map((over) => row('8', { ...full, ...over })),
      ]);
    expect([passed(), passed({})]).toEqual([false, true]);
    for (const none of [
      { head: sha('b') }, // the commit it was red on
      { at: hoursAgo(10) },
      { conclusion: 'failure' },
      { event: 'push' }, // took a verdict
      { event: 'pull_request' },
    ])
      expect({ none, passed: passed(none) }).toEqual({ none, passed: false });
  });

  test('an old run that is run again and fails: three passes from before that do not count', () => {
    const again = row('5', { attempt: 2, conclusion: 'failure', at: hoursAgo(30) });
    const old = { ...again, event: 'push', branch: 'main', startedAt: hoursAgo(1) };
    const passes = (h: number) =>
      ['6', '7', '8'].map((id) =>
        row(id, { event: 'schedule', branch: 'main', head: sha('c'), at: hoursAgo(h) }),
      );
    const since = (h: number, ...reds: Parameters<typeof flaky>[0]) =>
      flaky(reds).map((f) => `${f.run.id}-${f.attempt} ${passedSince(f, passes(h))}`);
    expect(since(4, at(old, 'x', 1), at(old, 'x', 2))).toEqual(['5-2 false']);
    expect(since(0.5, at(old, 'x', 1), at(old, 'x', 2))).toEqual(['5-2 true']);
    // It passed when it was run again: red 30 hours ago, no later.
    expect(since(4, at({ ...old, conclusion: 'success' }, 'x', 1))).toEqual(['5-1 true']);
    // The newest failure is the old run's, not that of the run that was made after it.
    const between = row('9', { event: 'push', branch: 'main', at: hoursAgo(20) });
    expect(since(4, at(between, 'x'), at(old, 'x', 2))).toEqual(['5-2 false']);
  });

  test('the attempts to read: a red end, and each one that was run again', () => {
    expect(redAttempts(row('1'))).toEqual([]);
    expect(redAttempts(row('1', { conclusion: 'failure', attempt: 2 }))).toEqual([1, 2]);
    expect(redAttempts(row('1', { status: 'in_progress', conclusion: '', attempt: 2 }))).toEqual([
      1,
    ]);
    expect(redAttempts(row('1', { conclusion: 'cancelled' }))).toEqual([]);
  });
});

test('never more commands at once than given, and all of them run', async () => {
  let running = 0;
  let most = 0;
  const run = gated(
    async () => {
      running += 1;
      most = Math.max(most, running);
      await Bun.sleep(1);
      running -= 1;
      return { code: 0, stdout: '', stderr: '', timedOut: false, ms: 1 };
    },
    3,
    () => 60_000,
  );
  expect(await Promise.all(Array.from({ length: 10 }, () => run(['x'])))).toHaveLength(10);
  expect(most).toBe(3);
});

test('a command has the time that is left when its turn comes, not when it was asked', async () => {
  let clock = 0;
  const given: (number | undefined)[] = [];
  const stalled: Runner = async (_argv, o) => {
    given.push(o?.timeoutMs);
    clock += Math.min(400, o?.timeoutMs ?? 400);
    return { code: 0, stdout: '', stderr: '', timedOut: false, ms: 1 };
  };
  const run = gated(stalled, 1, () => 1000 - clock);
  // As Gh asks: each with all of the budget, for they are asked at once.
  const all = await Promise.all(
    Array.from({ length: 6 }, () => run(['gh', 'x'], { timeoutMs: 1000 })),
  );
  expect(given).toEqual([1000, 600, 200]);
  expect(clock).toBe(1000);
  expect(all.map((r) => r.timedOut)).toEqual([false, false, false, true, true, true]);
  // A caller's shorter limit stands.
  clock = 0;
  await run(['gh', 'x'], { timeoutMs: 50 });
  expect(given.at(-1)).toBe(50);
});

test('a flaky test whose file changed since says by which commit; one that is not known says nothing', async () => {
  const failed = row('2', { conclusion: 'failure', event: 'push', branch: 'main' });
  const asked: unknown[] = [];
  const w = world({
    ci: [failed],
    logs: { '2-1': `${red('ui: it blinks')}${red('ui: it drifts')}${red('ui: it hangs')}` },
    changed: async (f) => {
      asked.push(f);
      if (f.test === 'ui: it blinks') return { what: 'test file', commit: 'abc1234' };
      return f.test === 'ui: it drifts' ? { what: 'helper', commit: 'def5678' } : undefined;
    },
  });
  await state(w.deps);
  expect(w.text()).toContain(
    '1x ui: it blinks (last: macos, main, 5h ago; test file changed after that run was made: abc1234) → bin/ci',
  );
  expect(w.text()).toContain('5h ago; helper changed after that run was made: def5678) → bin/ci');
  expect(w.text()).toContain('1x ui: it hangs (last: macos, main, 5h ago) → bin/ci');
  expect(asked).toContainEqual({ test: 'ui: it hangs', commit: failed.head, at: failed.at });
});

test('ages', () => {
  expect([0, 89, 90, 47 * 60, 48 * 60].map((m) => ago(m * 60_000))).toEqual([
    '0m',
    '89m',
    '2h',
    '47h',
    '2d',
  ]);
});
