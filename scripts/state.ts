// bin/state: where the project stands, in one call: main and its CI, the last nightly, the open PRs
// with their verdict, the open issues, the release, what production runs, and the tests that are red
// now and then. It reads and judges nothing: what to do about a line is the reader's call.

import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  renameSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { type Changed, changedSince, type FailedIn } from './lib/changed-since';
import { Causes, FailedTests, saysNothing } from './lib/ci-log';
import { type Runner, run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { Gh, type JobInfo, needGh, type RunRow } from './lib/gh';
import { eachLine } from './lib/log';
import { prStatus, type Verdict } from './lib/pr-status';
import { printable } from './lib/terminal';
import { basePolicy, facts, requiredChecks } from './pr-wait';

export const HELP = `Usage: bin/state
Where the project stands, on one screen; a line that asks for work ends with the command that goes on:
  main     its last commit and what CI says of it
  nightly  green, or the red jobs and tests of the last one, and for how many nights; under a red
           one, how the newest run by hand since ended that had all its jobs and its commit
  prs      each open PR with its verdict, in bin/pr-wait's words
  issues   the open ones
  release  the latest, and how many commits main has that it lacks
  web      the build https://lol.developerz.ai runs, against the last commit that changed web/
  relay    what $LOL_RELAY_HEALTH answers, the URL of a relay's /healthz; left out without it
  flaky    tests that were red on main, on two branches, or on a commit that then passed, in the
           last 60 runs of ci, but for those that passed 3 full runs since (the nightly, main's by
           hand) on other commits. "test file changed after that run was made: <sha>", or "helper
           changed …" for a header or module only tests use, is what the local clone says of main: a
           run tests what main was when it was made, also when it is run again. That commit may have
           mended the test, or not; without it nothing is known
It changes nothing and judges nothing. What does not answer within 20 s is one line that says so.
What the logs of finished runs said is kept in tmp/lol/state/, so only the first call reads them.

Exit codes: 0 it could say something · 1 nothing answered · 64 bad usage · 75 gh or bun is missing`;

const WEB = 'https://lol.developerz.ai';

/** All of it: a source that is slower is a line that says so. */
const BUDGET_MS = 20_000;
/** gh processes at once. */
const CALLS = 10;
/** Runs of ci that are searched for tests red now and then. */
const WINDOW = 60;
/** Green runs of every job since a test was last red, on other commits, that end its flakiness. */
const PASSES = 3;
/** Lines a part shows at most; the rest is a number. */
const SHOWN = 10;
const HOUR = 3_600_000;
/** GitHub drops a slot of the schedule now and then (ci/nightly-watch.sh files the issue). */
const NIGHTLY_LATE_MS = 36 * HOUR;

/** Jobs of ci.yml that only add up the others: their logs name no cause of their own. */
const SUMS = new Set(['check', 'web-verdict']);

export interface RedJob {
  readonly name: string;
  readonly tests: readonly string[];
  /** What broke where no test is named: the first line of the cause. */
  readonly cause: string;
}

const clip = (text: string, width: number): string =>
  text.length > width ? `${text.slice(0, width - 1)}…` : text;

const firstLine = (error: unknown): string =>
  clip((error instanceof Error ? error.message : String(error)).split('\n')[0] ?? '', 140);

/** `40m`, `7h`, `3d` */
export const ago = (ms: number): string => {
  const minutes = Math.max(0, Math.round(ms / 60_000));
  if (minutes < 90) return `${minutes}m`;
  const hours = Math.round(minutes / 60);
  return hours < 48 ? `${hours}h` : `${Math.round(hours / 24)}d`;
};

/**
 * `runner`, at most `slots` of its commands at a time. Each may take what `left` says when its turn
 * comes: a limit from when it was asked would begin anew after the wait. With nothing left it is not
 * started.
 */
export function gated(runner: Runner, slots: number, left: () => number): Runner {
  let free = slots;
  const waiting: (() => void)[] = [];
  return async (argv, options) => {
    if (free > 0) free -= 1;
    else await new Promise<void>((resolve) => waiting.push(resolve));
    try {
      const timeoutMs = Math.min(options?.timeoutMs ?? Number.POSITIVE_INFINITY, left());
      if (timeoutMs <= 0) return { code: 124, stdout: '', stderr: '', timedOut: true, ms: 0 };
      return await runner(argv, { ...options, timeoutMs });
    } finally {
      const next = waiting.shift();
      if (next === undefined) free += 1;
      else next();
    }
  };
}

/** By `<run>-<attempt>`. */
interface Kept {
  /** The red jobs, from their logs. */
  readonly runs: Record<string, readonly RedJob[]>;
  /** How each job that was not skipped ended, by its name. */
  readonly ends: Record<string, Readonly<Record<string, string>>>;
}

/**
 * The jobs of finished attempts, and what the logs of the red ones say. A finished attempt never
 * changes, so what was read of it is kept in `file`, which holds only what the last call asked for:
 * it cannot grow.
 */
export class RedJobs {
  /** Of the rules that read a log and of the file's shape: a change to them reads the logs again. */
  private static readonly VERSION = 5;
  private readonly kept: Kept;
  private readonly asked = new Map<string, Promise<readonly RedJob[]>>();
  private readonly lists = new Map<string, Promise<readonly JobInfo[]>>();
  private readonly read: Kept = { runs: {}, ends: {} };

  constructor(
    private readonly gh: Gh,
    private readonly file: string,
  ) {
    let kept: Partial<Kept> & { version?: number } = {};
    try {
      if (existsSync(file)) kept = JSON.parse(readFileSync(file, 'utf8')) as typeof kept;
    } catch {
      // Not JSON: it is written anew below.
    }
    const { runs = {}, ends = {} } = kept.version === RedJobs.VERSION ? kept : {};
    this.kept = { runs, ends };
  }

  /** Rejects when GitHub does not give the jobs or a log: then nothing is kept of the attempt. */
  of(id: string, attempt: number): Promise<readonly RedJob[]> {
    const key = `${id}-${attempt}`;
    const asked = this.asked.get(key) ?? this.fetch(key, id, attempt);
    this.asked.set(key, asked);
    return asked;
  }

  /** How its jobs ended, without the skipped ones. Rejects when GitHub does not give them. */
  async ends(id: string, attempt: number): Promise<Readonly<Record<string, string>>> {
    const key = `${id}-${attempt}`;
    const ends =
      this.kept.ends[key] ??
      Object.fromEntries(
        (await this.list(key, id, attempt))
          .filter((j) => j.conclusion !== 'skipped')
          .map((j) => [j.name, j.conclusion]),
      );
    this.read.ends[key] = ends;
    return ends;
  }

  /** One call for `of` and `ends`. */
  private list(key: string, id: string, attempt: number): Promise<readonly JobInfo[]> {
    const list = this.lists.get(key) ?? this.gh.jobsOf(id, attempt);
    this.lists.set(key, list);
    return list;
  }

  private async fetch(key: string, id: string, attempt: number): Promise<readonly RedJob[]> {
    const jobs =
      this.kept.runs[key] ??
      (await Promise.all(
        (
          await this.list(key, id, attempt)
        )
          .filter((j) => ['failure', 'timed_out'].includes(j.conclusion) && !SUMS.has(j.name))
          .map((j) => this.readLog(j.id, j.name)),
      ));
    this.read.runs[key] = jobs;
    return jobs;
  }

  private async readLog(id: string, name: string): Promise<RedJob> {
    const scratch = mkdtempSync(join(tmpdir(), 'lol-state-'));
    try {
      const log = join(scratch, 'job.log');
      await this.gh.jobLog(id, log);
      const tests = new FailedTests();
      const causes = new Causes();
      await eachLine(log, (line) => {
        tests.push(line);
        causes.push(line);
      });
      const cause = causes.lines().find((l) => !saysNothing(l)) ?? causes.tail().at(-1) ?? '';
      return { name, tests: tests.names(), cause: cause.trim() };
    } finally {
      rmSync(scratch, { recursive: true, force: true });
    }
  }

  /** Two calls at once: the last one's file stands, whole. */
  save(): void {
    if (this.asked.size === 0) return; // GitHub gave no list of runs: what is kept is still true.
    mkdirSync(dirname(this.file), { recursive: true });
    const part = `${this.file}.${process.pid}`;
    writeFileSync(part, JSON.stringify({ version: RedJobs.VERSION, ...this.read }));
    renameSync(part, this.file);
  }
}

export interface Red {
  readonly test: string;
  readonly job: string;
  readonly run: RunRow;
  readonly attempt: number;
}

export interface Flaky extends Red {
  /** Attempts it was red in; the other fields are the newest one's. */
  readonly times: number;
}

/** When that attempt began; of one between the first and the newest, which the list of runs does not
 * date, the time of the newest: rather a test too many than one that is hidden. */
const redAt = ({ run, attempt }: Red): string => (attempt === 1 ? run.at : run.startedAt);

/** What is main's: its pushes and nightlies. */
const onMain = (r: RunRow): boolean => r.branch === 'main' && r.event !== 'pull_request';

/**
 * The tests whose red was hardly the change's: on main, on two branches that have nothing to do with
 * each other, or on a commit that passed when it was run again. Two pushes of one branch are one
 * piece of work, and red in both is no more than its own.
 */
export function flaky(reds: readonly Red[]): Flaky[] {
  const byTest = new Map<string, Red[]>();
  for (const r of reds) {
    byTest.set(r.test, [...(byTest.get(r.test) ?? []), r]);
  }
  return [...byTest.values()]
    .filter(
      (all) =>
        all.some((r) => onMain(r.run)) ||
        all.some((r) => r.attempt < r.run.attempt && r.run.conclusion === 'success') ||
        new Set(all.map((r) => r.run.branch)).size > 1,
    )
    .map((all) => ({
      ...all.reduce((a, b) => (redAt(b) > redAt(a) ? b : a)),
      times: new Set(all.map((r) => `${r.run.id}-${r.attempt}`)).size,
    }))
    .sort((a, b) => b.times - a.times || redAt(b).localeCompare(redAt(a)));
}

/** Has it passed so often since? A push to main takes its pull request's verdict: it ran no test. */
export const passedSince = (red: Flaky, runs: readonly RunRow[]): boolean =>
  runs.filter(
    (r) =>
      onMain(r) &&
      r.event !== 'push' &&
      r.conclusion === 'success' &&
      r.at > redAt(red) &&
      r.head !== red.run.head,
  ).length >= PASSES;

/** The attempts of a run that ended red: the last one by its conclusion, and each one before it,
 * which someone ran again. */
export const redAttempts = (r: RunRow): number[] => {
  const before = Array.from({ length: r.attempt - 1 }, (_, i) => i + 1);
  const red = r.status === 'completed' && ['failure', 'timed_out'].includes(r.conclusion);
  return red ? [...before, r.attempt] : before;
};

/** What shows an attempt's failures: bin/ci-failures reads a run's newest alone. */
const showRun = (r: RunRow, attempt: number): string =>
  attempt === r.attempt
    ? `bin/ci-failures --run ${r.id}`
    : `gh run view ${r.id} --attempt ${attempt} --log-failed`;

const nextFor = (verdict: Verdict, pr: number): string =>
  ({
    green: `bin/pr-merge ${pr}`,
    pending: `bin/pr-wait ${pr}`,
    failing: `bin/ci-failures ${pr}`,
    infra: `bin/ci-failures ${pr}`,
    threads: `bin/pr-threads ${pr}`,
    unmergeable: `gh pr checkout ${pr}`,
    stalled: `gh pr checks ${pr}`,
  })[verdict];

export interface Answer {
  readonly status: number;
  readonly build: string;
  readonly text: string;
}

export interface Deps {
  readonly gh: Gh;
  readonly red: RedJobs;
  /** The review policy on main, which says what a PR's verdict needs. */
  readonly policy: () => Promise<string | undefined>;
  /** What changed on main since, the test's file or a helper of it, as far as the clone can tell. */
  readonly changedSince: (failed: FailedIn) => Promise<Changed | undefined>;
  readonly get: (url: string) => Promise<Answer>;
  /** Our relay's /healthz: its address is not public, so it is not in this tree. */
  readonly relay?: string | undefined;
  readonly now: () => number;
  readonly write: (text: string) => void;
}

/** The first `SHOWN` lines, and how many more there are. */
const capped = (lines: readonly string[], more: string): string[] =>
  lines.length <= SHOWN
    ? [...lines]
    : [...lines.slice(0, SHOWN), `${lines.length - SHOWN} more: ${more}`];

const word = (r: RunRow): string =>
  r.status !== 'completed' ? 'running' : r.conclusion === 'success' ? 'green' : r.conclusion;

async function mainNow({ gh, now }: Deps): Promise<string[]> {
  const tip = await gh.lastCommit('main');
  if (tip === undefined) return ['no commit'];
  const newest = new Map<string, RunRow>();
  for (const r of await gh.runRows(`runs?head_sha=${tip.sha}&per_page=100`))
    if (onMain(r) && r.event !== 'schedule' && !newest.has(r.workflowId))
      newest.set(r.workflowId, r);
  const runs = [...newest.values()];
  const ci = runs.find((r) => r.path.endsWith('/ci.yml'));
  const red = runs.filter((r) => !['green', 'running', 'skipped'].includes(word(r)));
  return [
    `${tip.sha.slice(0, 7)} ${clip(tip.title, 80)} · ${ago(now() - Date.parse(tip.at))} ago · ci ${ci === undefined ? 'has not begun' : word(ci)}`,
    ...red.map((r) => `${r.workflow} ${word(r)} → ${showRun(r, r.attempt)}`),
  ];
}

/**
 * How the newest full run after a red nightly ended: its verdict stands until the next one, also
 * when what it found is mended. Full is a run by hand alone: ci.yml gives it what it gives the
 * nightly (every leg, tidy over every file, every test on macOS, the fuzz run), and a push less,
 * under the same job names. Those names are compared all the same: a run that lacks one of the
 * nightly's jobs, or had it cancelled, says nothing of it.
 */
async function sinceNightly({ gh, red, now }: Deps, last: RunRow): Promise<string[]> {
  const byHand = await gh.runRows(
    'workflows/ci.yml/runs?event=workflow_dispatch&branch=main&per_page=20',
  );
  const isVerdict = (conclusion = ''): boolean =>
    ['success', 'failure', 'timed_out'].includes(conclusion);
  const ended = byHand
    .filter((r) => r.startedAt > last.startedAt && isVerdict(r.conclusion))
    .sort((a, b) => b.startedAt.localeCompare(a.startedAt));
  for (const r of ended) {
    const [jobs, again, lacks] = await Promise.all([
      red.ends(last.id, last.attempt),
      red.ends(r.id, r.attempt),
      r.head === last.head ? 0 : gh.behindBy(last.head, r.head),
    ]);
    if (lacks > 0 || !Object.keys(jobs).every((j) => isVerdict(again[j]))) continue;
    const attempt = r.attempt > 1 ? `, attempt ${r.attempt}` : '';
    const when = `a run of all its jobs, ${ago(now() - Date.parse(r.startedAt))} ago, at ${r.head.slice(0, 7)}${attempt}`;
    return [
      r.conclusion === 'success'
        ? `passed since: ${when} → gh run view ${r.id}`
        : `red again since: ${when} → ${showRun(r, r.attempt)}`,
    ];
  }
  return [];
}

async function nightly(deps: Deps): Promise<string[]> {
  const { gh, red, now } = deps;
  const runs = await gh.runRows('workflows/ci.yml/runs?event=schedule&per_page=20');
  const done = runs.filter((r) => r.status === 'completed');
  const [last] = done;
  const [newest] = runs;
  const since: string[] = [];
  if (newest !== undefined && newest.status !== 'completed')
    since.push(
      `the newest is ${newest.status.replace('_', ' ')}, for ${ago(now() - Date.parse(newest.at))} → gh run watch ${newest.id}`,
    );
  if (last === undefined) return since.length > 0 ? since : ['none yet → gh workflow run ci.yml'];
  const age = now() - Date.parse(last.at);
  const when = `${ago(age)} ago, at ${last.head.slice(0, 7)}`;
  if (age > NIGHTLY_LATE_MS && newest === last)
    since.push('no nightly since → gh workflow run ci.yml');
  if (last.conclusion === 'success') return [`green, ${when}`, ...since];
  const green = done.findIndex((r) => r.conclusion === 'success');
  const nights = green === -1 ? done.length : green;
  const [jobs, later] = await Promise.all([
    red
      .of(last.id, last.attempt)
      .catch((e: unknown) => [{ name: 'jobs not known', tests: [], cause: firstLine(e) }]),
    sinceNightly(deps, last).catch((e: unknown) => [`passed since? not known: ${firstLine(e)}`]),
  ]);
  return [
    `${last.conclusion}${nights > 1 ? `, night ${nights} in a row` : ''}, ${when} → ${showRun(last, last.attempt)}`,
    ...capped(
      jobs.flatMap((j) =>
        (j.tests.length > 0 ? j.tests : [j.cause]).map((t) => `  ${j.name}: ${clip(t, 110)}`),
      ),
      showRun(last, last.attempt),
    ),
    ...later,
    ...since,
  ];
}

async function prs({ gh, policy }: Deps): Promise<string[]> {
  const [open, yaml] = await Promise.all([gh.open('pr'), policy()]);
  const reads = { gh, required: requiredChecks(yaml ?? ''), requireDz: yaml !== undefined };
  const lines = open.map(async ({ number, title }) => {
    const name = `#${number} ${clip(title, 60)}`;
    try {
      // One look, not a wait: how long it has been pending is not known.
      const { verdict, why } = prStatus(await facts(reads, number, () => 0));
      return `${name}: ${verdict} (${clip(why, 70)}) → ${nextFor(verdict, number)}`;
    } catch (error) {
      return `${name}: not known (${firstLine(error)})`;
    }
  });
  return open.length === 0 ? ['none open'] : Promise.all(lines);
}

async function issues({ gh, now }: Deps): Promise<string[]> {
  const open = await gh.open('issue');
  const lines = open.map(
    (i) => `#${i.number} ${clip(i.title, 90)} · ${ago(now() - Date.parse(i.createdAt))}`,
  );
  return open.length === 0 ? ['none open'] : capped(lines, 'gh issue list');
}

async function release({ gh, now }: Deps): Promise<string[]> {
  const last = await gh.latestRelease();
  if (last === undefined) return ['none yet'];
  const ahead = await gh.behindBy('main', last.tagName);
  const more = ahead === 0 ? 'main has nothing more' : `main is ${ahead} commit(s) ahead`;
  return [`${last.tagName}, ${ago(now() - Date.parse(last.publishedAt))} ago · ${more}`];
}

async function web({ gh, get, now }: Deps): Promise<string[]> {
  const [answer, want] = await Promise.all([get(WEB), gh.lastCommit('main', 'web')]);
  const { build, status } = answer;
  if (status !== 200 || !/^[0-9a-f]{40}$/.test(build))
    return [
      `${WEB} answers ${status}${build === '' ? ' and names no build' : ''} → curl -I ${WEB}`,
    ];
  if (want === undefined) return [`runs ${build.slice(0, 7)}`];
  const lacks = build === want.sha ? 0 : await gh.behindBy(want.sha, build);
  const change = `${want.sha.slice(0, 7)} ${clip(want.title, 60)} · ${ago(now() - Date.parse(want.at))} ago`;
  return lacks === 0
    ? [`runs ${build.slice(0, 7)}, with the last change of web/ (${change})`]
    : [
        `runs ${build.slice(0, 7)}, without the last change of web/ (${change}) → gh run list --workflow web-images.yml`,
      ];
}

async function relay({ get, relay: url = '' }: Deps): Promise<string[]> {
  const { status, text } = await get(url);
  const said = clip(text.trim().split('\n')[0] ?? '', 60);
  return [status === 200 ? said || 'ok' : `${status} ${said} → curl -i ${url}`];
}

async function flakyTests({ gh, red, now, changedSince }: Deps): Promise<string[]> {
  const runs = await gh.runRows(`workflows/ci.yml/runs?per_page=${WINDOW}`);
  const reds: Red[] = [];
  let unread = 0;
  await Promise.all(
    runs.flatMap((r) =>
      redAttempts(r).map(async (attempt) => {
        try {
          for (const job of await red.of(r.id, attempt))
            for (const test of job.tests) reds.push({ test, job: job.name, run: r, attempt });
        } catch {
          unread += 1; // Its logs are gone, or GitHub was too slow: said below, by number.
        }
      }),
    ),
  );
  const oldest = runs.at(-1);
  const window = `${runs.length} runs of ci in ${ago(now() - Date.parse(oldest?.at ?? ''))}`;
  const all = flaky(reds);
  const found = all.filter((f) => !passedSince(f, runs));
  const over = all.length - found.length;
  const passed = over === 0 ? '' : `; ${over} more passed ${PASSES} full runs since`;
  const changes = await Promise.all(
    found
      .slice(0, SHOWN)
      .map(({ test, run }) => changedSince({ test, commit: run.head, at: run.at })),
  );
  return [
    `${found.length === 0 ? 'no test' : found.length} in ${window}${passed}`,
    ...capped(
      found.map((f, i) => {
        const where = onMain(f.run) ? 'main' : f.run.branch;
        const last = `last: ${f.job}, ${where}, ${ago(now() - Date.parse(redAt(f)))} ago`;
        const change = changes[i];
        const changed =
          change === undefined
            ? ''
            : `; ${change.what} changed after that run was made: ${change.commit}`;
        return `  ${f.times}x ${clip(f.test, 90)} (${last}${changed}) → ${showRun(f.run, f.attempt)}`;
      }),
      'gh run list --workflow ci.yml --status failure',
    ),
    ...(unread === 0 ? [] : [`${unread} red run(s) not read: bin/state again tries them`]),
  ];
}

const PARTS: readonly (readonly [string, (deps: Deps) => Promise<string[]>])[] = [
  ['main', mainNow],
  ['nightly', nightly],
  ['prs', prs],
  ['issues', issues],
  ['release', release],
  ['web', web],
  ['relay', relay],
  ['flaky', flakyTests],
];

export async function state(deps: Deps): Promise<number> {
  let answered = 0;
  const asked = PARTS.filter(([label]) => label !== 'relay' || (deps.relay ?? '') !== '');
  const parts = asked.map(async ([label, read]) => {
    let lines: string[];
    try {
      lines = await read(deps);
      answered += 1;
    } catch (error) {
      lines = [`no answer: ${firstLine(error)}`];
    }
    // What a title, a log or a server said goes to a terminal.
    return lines.map((l, i) => `${(i === 0 ? label : '').padEnd(8)} ${printable(l)}\n`).join('');
  });
  // In the order of PARTS, each as soon as it and those before it are known.
  for (const part of parts) deps.write(await part);
  try {
    deps.red.save();
  } catch (error) {
    deps.write(`cache    not kept, so the next call reads the logs again: ${firstLine(error)}\n`);
  }
  return answered === 0 ? EXIT.red : EXIT.ok;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (args.positional.length > 0) throw usage(HELP);
    needGh('bin/state');
    const root = join(import.meta.dir, '..');
    const started = performance.now();
    const left = (): number => BUDGET_MS - (performance.now() - started);
    const runner = gated(run, CALLS, left);
    const gh = new Gh(runner, root, left);
    return state({
      gh,
      red: new RedJobs(gh, join(root, 'tmp/lol/state/red-jobs.json')),
      policy: () => basePolicy(root, left, undefined, runner),
      changedSince: (failed) => changedSince(runner, root, failed),
      get: async (url) => {
        const signal = AbortSignal.timeout(Math.max(1, left()));
        const r = await fetch(url, { signal });
        return {
          status: r.status,
          build: r.headers.get('x-ultimate-build') ?? '',
          text: await r.text(),
        };
      },
      relay: process.env['LOL_RELAY_HEALTH'],
      now: () => Date.now(),
      write: (text) => process.stdout.write(text),
    });
  });
}
