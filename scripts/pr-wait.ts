// bin/pr-wait <pr> [--timeout 30m]: wait for a PR's verdict without polling, then print one
// summary. A small bootstrap helper for the agents building lol: once v0.1.0 ships, lol's own
// pr_status / pr_wait tools (docs/idea/15-contracts.md § 3b) replace it, verdicts included.
//
// It sleeps on GitHub's event stream (`gh event listen`: check suites, reviews, pushes, state)
// and reads the PR once per event, so many waiting agents cost nothing between events.

import { join } from 'node:path';
import { flagRepo, flagString, onlyFlags, parseArgs, parseDuration } from './lib/args';
import { type DzReview, isDzReview, parseDzReview, standsOn } from './lib/dz';
import { type Runner, run } from './lib/exec';
import { EXIT, main, ScriptExit, shutdown, usage } from './lib/exit';
import { actionsJob, type FailedJob, Gh, needGh, withRepo } from './lib/gh';
import { exitFor, type PrFacts, prStatus, type Status } from './lib/pr-status';
import { patient } from './lib/quota';

export const HELP = `Usage: bin/pr-wait <pr> [--timeout <dur>] [--repo <owner/name>]
  dur: 90s, 30m, 1h or seconds (default 30m) · --repo: the PR's repo (default: lol's own; the
  bin/ wrapper runs from lol's root)

Waits for the PR's verdict, in the vocabulary of lol's pr_status tool:
  green        every check passed (the required ones registered on this head), developerz.ai
               reviewed this head with no critical or major finding, no unresolved thread
  pending      still running (exit 2 at the timeout: call it again)
  failing      a check failed: bin/ci-failures <pr> (the line it prints) shows each job's cause
  infra        every failed job never ran: re-run it (bin/ci-failures <pr> prints each job's
               gh run rerun line), nothing to fix
  threads      findings or unresolved review threads: it prints the round's commands
               (bin/pr-threads, bin/pr-reply); fix, reply, push
  unmergeable  conflicts, or the PR is closed
  stalled      no check registered for 15 minutes, or pending for 2 hours (a push restarts both)
A failed check ends the wait at once: the fix is a push. That includes revert-guard (bin/revert-guard):
the PR, merged, deletes lines main added since the branch forked; each file:line is listed with
the commit that added it. Rebase and keep them, or push a commit with "revert-ok: <reason>" in its
message.

Exit codes: 0 green (it prints the bin/pr-merge line that lands it) · 1 any other
verdict · 2 timed out while pending, or GitHub's hourly quota is used up and refills after the
timeout (before it, the wait goes on) · 64 bad usage · 75 gh or bun is missing`;

/** The developerz.ai reviewer's GitHub App account, exactly. */
const DZ_LOGIN = 'developerz-ai[bot]';
const LISTEN_CAP_S = 300;

/**
 * pr.required_checks from .dz/maintainer/maintainer.yml, parsed as YAML (block or flow list). A
 * policy that does not parse, or whose list is not strings, is an error: never "nothing required".
 */
export function requiredChecks(yaml: string): string[] {
  if (yaml.trim() === '') return [];
  let doc: unknown;
  try {
    doc = Bun.YAML.parse(yaml);
  } catch (error) {
    throw new ScriptExit(
      EXIT.red,
      `bin/pr-wait: the review policy is not valid YAML: ${String(error)}`,
    );
  }
  const pr = (doc as { pr?: { required_checks?: unknown } } | null)?.pr;
  const list = pr?.required_checks;
  if (list === undefined || list === null) return [];
  if (!Array.isArray(list) || !list.every((x) => typeof x === 'string'))
    throw new ScriptExit(
      EXIT.red,
      'bin/pr-wait: pr.required_checks in the review policy is not a list of names',
    );
  return list as string[];
}

/**
 * .dz/maintainer/maintainer.yml on the repo's default branch, read from GitHub: undefined when
 * another repo's branch has none (404). Never from the checkout under review, and a failed read is an error,
 * never "no policy".
 */
export async function basePolicy(
  root: string,
  left: () => number,
  repo?: string,
  runner: Runner = run,
): Promise<string | undefined> {
  const path = 'repos/{owner}/{repo}/contents/.dz/maintainer/maintainer.yml';
  const args = withRepo(['api', '-H', 'Accept: application/vnd.github.raw', path], repo);
  const r = await patient(runner, { left })(['gh', ...args], {
    cwd: root,
    timeoutMs: Math.max(1, left()),
  });
  if (r.code === 0) return r.stdout;
  if (r.timedOut)
    throw new ScriptExit(EXIT.timeout, 'bin/pr-wait: timed out reading the review policy');
  // Another repo (--repo) may have no policy; lol's own always has one, so there a 404 is a
  // broken read (a moved file, a wrong remote), never "no policy".
  if (repo !== undefined && /HTTP 404/.test(r.stderr)) return undefined;
  throw new ScriptExit(EXIT.red, `bin/pr-wait: cannot read the review policy: ${r.stderr.trim()}`);
}

/** What every verdict read may still take: the rest of the budget, never more. */
export const remaining = (budgetMs: number, started: number, now: number): number =>
  budgetMs - (now - started);

export interface Listening {
  /** Resolves once the stream is attached (events after it are delivered) or listen gave up. */
  readonly attached: Promise<void>;
  /** gh's exit: 0 an event, 8 its timeout, anything else: no event stream here. */
  readonly done: Promise<number>;
  stop(): void;
}

export type Listen = (url: string, seconds: number) => Listening;

const EVENTS = [
  'com.github.pull_request.check_suite.status.changed.v1',
  'com.github.pull_request.review.submitted.v1',
  'com.github.pull_request.head.changed.v1',
  'com.github.pull_request.state.changed.v1',
].join(',');

export const ghListen: Listen = (url, seconds) => {
  const proc = Bun.spawn(
    ['gh', 'event', 'listen', '--resource', url, '--timeout', `${seconds}s`, '--event', EVENTS],
    {
      stdin: 'ignore',
      stdout: 'ignore',
      stderr: 'pipe',
    },
  );
  // gh prints a status line on stderr once the stream is attached.
  const attached = (async (): Promise<void> => {
    const reader = proc.stderr.getReader();
    await reader.read();
    reader.releaseLock();
  })();
  // Ctrl-C ends the listen too: the wait never outlives its script.
  const stop = (): void => proc.kill();
  shutdown.signal.addEventListener('abort', stop);
  const done = proc.exited.finally(() => shutdown.signal.removeEventListener('abort', stop));
  return { attached, done, stop };
};

export interface Deps {
  readonly gh: Gh;
  readonly listen: Listen;
  readonly now: () => number;
  readonly sleep: (ms: number) => Promise<void>;
  readonly write: (text: string) => void;
  readonly required: readonly string[];
  /** developerz.ai reviews this repo (its policy is on the base branch): green needs its review of the head. */
  readonly requireDz: boolean;
  /** --repo: every command printed for a next step carries it. */
  readonly repo?: string;
}

/** How long this wait has watched the given head: a push starts the count again. */
type Watched = (head: string) => number;

/** What a verdict is read with. */
export type Reads = Pick<Deps, 'gh' | 'required' | 'requireDz'>;

/** All that prStatus decides a PR's verdict from, read now. */
export async function facts(
  deps: Reads,
  pr: number,
  watched: Watched,
  tries = 3,
): Promise<PrFacts> {
  const view = await deps.gh.prView(pr);
  watched(view.head);
  const checks = await deps.gh.checks(pr);
  const runs = new Set(
    checks.filter((c) => c.bucket === 'fail').flatMap((c) => actionsJob(c.link)?.run ?? []),
  );
  const failedJobs: FailedJob[] = [];
  for (const id of runs) failedJobs.push(...(await deps.gh.failedJobs(id)));
  const dzReview = await deps.gh.latestReview(pr, DZ_LOGIN, isDzReview);
  const dzBody = dzReview?.body;
  const threads = await deps.gh.threads(pr);
  // A push while reading would pair one head's checks with another's review: read again.
  const after = await deps.gh.prView(pr);
  // Both heads are counted, a retry or not: a push seen only here still starts the count again.
  const waitedMs = watched(after.head);
  if (after.head !== view.head) {
    if (tries > 1) return facts(deps, pr, watched, tries - 1);
    return {
      pr: after,
      checks: [],
      failedJobs: [],
      required: deps.required,
      requireDz: true,
      dzBody: undefined,
      dz: undefined,
      unresolvedThreads: 0,
      waitedMs,
    };
  }
  return {
    pr: view,
    checks,
    failedJobs,
    required: deps.required,
    requireDz: deps.requireDz,
    dzBody,
    dz: dzReview === undefined ? undefined : await dzVerdict(deps, pr, dzReview),
    unresolvedThreads: threads.filter((t) => !t.resolved).length,
    waitedMs,
  };
}

/** The review's own verdict, or that of the earlier one it says still stands: GitHub's state too. */
async function dzVerdict(
  deps: Reads,
  pr: number,
  review: { body: string; state: string },
  hops = 5, // main came in that often with nothing else pushed; more is nobody's branch
): Promise<DzReview | undefined> {
  const own = parseDzReview(review.body, review.state);
  const before = standsOn(review);
  if (own === undefined || before === undefined || hops === 0) return own;
  const read = await deps.gh.latestReview(pr, DZ_LOGIN, (body) =>
    Boolean(parseDzReview(body, 'COMMENTED')?.head.startsWith(before)),
  );
  const stands = read === undefined ? undefined : await dzVerdict(deps, pr, read, hops - 1);
  return stands === undefined ? own : { ...stands, head: own.head };
}

function summary(deps: Deps, f: PrFacts, status: Status, note?: string): void {
  const w = deps.write;
  // The PR every printed command names: with --repo, that repo's, never lol's own of that number.
  const on = `${f.pr.number}${deps.repo === undefined ? '' : ` --repo ${deps.repo}`}`;
  w(
    `bin/pr-wait: #${f.pr.number} ${f.pr.headRef} at ${f.pr.head.slice(0, 9)}: ${status.verdict}${note === undefined ? '' : ` (${note})`}\n`,
  );
  w(`  why: ${status.why}\n`);
  for (const c of f.checks) w(`  ${c.bucket.padEnd(8)} ${c.name}\n`);
  for (const name of f.required) {
    if (!f.checks.some((c) => c.name === name))
      w(`  missing  ${name} (required, not registered on this head)\n`);
  }
  if (f.dzBody === undefined) w('  developerz.ai: no review\n');
  else if (f.dz === undefined)
    w('  developerz.ai: a review it cannot read (no verdict or counts line)\n');
  else {
    const which = f.dz.head === f.pr.head ? 'this head' : `an older head ${f.dz.head.slice(0, 9)}`;
    w(
      `  developerz.ai: ${f.dz.verdict} on ${which}; Critical ${f.dz.critical} · Major ${f.dz.major} · Minor ${f.dz.minor} · Nit ${f.dz.nit}\n`,
    );
  }
  w(
    `  unresolved threads: ${f.unresolvedThreads}${f.unresolvedThreads > 0 ? ` (bin/pr-threads ${on})` : ''}\n`,
  );
  if (status.verdict === 'threads') {
    // The round starts with the split: it makes the round's directory and prints the rest.
    w(
      `  next: bin/pr-threads ${on} --split <rules.json> (it prints the round directory and the bin/pr-reply line that posts the answers)\n`,
    );
  }
  // Each failed job's steps, cause, local repro and rerun line: bin/ci-failures reads the logs.
  if (status.verdict === 'failing' || status.verdict === 'infra')
    w(`  next: bin/ci-failures ${on}\n`);
  if (status.verdict === 'green' && f.pr.state !== 'MERGED') {
    // Not a raw gh pr merge: green checks on a head the base moved past never ran on top of the
    // base's new commits. bin/pr-merge merges only a head that contains the base's tip.
    w(`  merge: bin/pr-merge ${on}\n`);
  }
}

/** Waits up to budgetMs; returns the exit code. `verdict.head` is the head the verdict is of. */
export async function waitPr(
  deps: Deps,
  pr: number,
  budgetMs: number,
  verdict: { head: string } = { head: '' },
): Promise<number> {
  const start = deps.now();
  let eventsWork = true;
  let current = { head: '', since: start };
  const watched: Watched = (head) => {
    // The first head counts from the start of the wait, a pushed one from when it was first seen.
    if (head !== current.head) current = { head, since: current.head === '' ? start : deps.now() };
    return deps.now() - current.since;
  };
  // Attached before each read but the first: an event between a read and the attach is not
  // replayed, so the read after it is the one to trust, and one read an event is enough.
  let listening: Listening | undefined;
  try {
    for (;;) {
      const waited = deps.now() - start;
      const f = await facts(deps, pr, watched);
      const status = prStatus(f);
      if (status.verdict !== 'pending') {
        summary(deps, f, status);
        verdict.head = f.pr.head;
        return exitFor(status.verdict);
      }
      if (waited >= budgetMs) {
        summary(deps, f, status, 'timed out, still pending');
        return EXIT.timeout;
      }
      const code = await listening?.done;
      listening = undefined;
      if (code !== undefined && code !== 0 && code !== 8) {
        eventsWork = false;
        deps.write('bin/pr-wait: gh event listen is unavailable here; reading every 30-45 s\n');
      }
      const left = budgetMs - (deps.now() - start);
      if (left <= 0) continue;
      if (eventsWork) {
        listening = deps.listen(
          f.pr.url,
          Math.max(1, Math.ceil(Math.min(left, LISTEN_CAP_S * 1000) / 1000)),
        );
        await listening.attached;
      } else {
        // No event stream: one read per 30-45 s, jittered so many waiters do not move together.
        await deps.sleep(Math.min(left, 30_000 + Math.floor(Math.random() * 15_000)));
      }
    }
  } finally {
    // Leaving the wait any way (a verdict, an error, Ctrl-C) stops and reaps the listener.
    listening?.stop();
    await listening?.done;
  }
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, ['timeout', 'repo']);
    const repo = flagRepo(args);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const pr = Number((args.positional[0] ?? '').replace(/^#/, ''));
    if (args.positional.length !== 1 || !Number.isInteger(pr) || pr <= 0) throw usage(HELP);
    needGh('bin/pr-wait');
    const timeout = flagString(args, 'timeout') ?? '30m';
    const budget = parseDuration(timeout);
    if (budget === undefined)
      throw usage(`bin/pr-wait: bad --timeout ${timeout} (e.g. 90s, 30m, 1h)`);
    const root = join(import.meta.dir, '..');
    // The review policy comes from the trusted base branch, never from the checkout under review.
    // The deadline starts now, and the policy read is bounded by it like every verdict read.
    const started = Date.now();
    const left = (): number => remaining(budget, started, Date.now());
    const policy = await basePolicy(root, left, repo);
    const env = process.env['LOL_REQUIRED_CHECKS'];
    const required =
      env === undefined ? requiredChecks(policy ?? '') : env.split(',').filter((x) => x !== '');
    return waitPr(
      {
        gh: new Gh(run, root, left, repo),
        listen: ghListen,
        now: () => Date.now(),
        sleep: (ms) => Bun.sleep(ms),
        write: (t) => process.stdout.write(t),
        required,
        requireDz: policy !== undefined,
        ...(repo === undefined ? {} : { repo }),
      },
      pr,
      budget,
    );
  });
}
