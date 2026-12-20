// bin/pr-merge <pr> [--timeout 2h]: merge a PR only when the CI that passed was built on top of
// the base branch as it is now. Two PRs that each passed alone can break the base when merged
// minutes apart (a signature change in one, a new caller in the other): neither run saw both.
//
// GitHub keeps no record of the base a run was built on (a run's pull_requests[].base is the live
// PR, and empties once it merges), so the check is one GitHub can answer: the head contains the
// base's tip. A green run on such a head built exactly that tree. When the base moved, the branch
// is updated on GitHub (a merge commit: no force-push), the wait starts again on the new head, and
// the merge pins the head that went green.

import { join } from 'node:path';
import { flagRepo, flagString, onlyFlags, parseArgs, parseDuration } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, ScriptExit, usage } from './lib/exit';
import { Gh, needGh } from './lib/gh';
import { basePolicy, type Deps, ghListen, remaining, requiredChecks, waitPr } from './pr-wait';

export const HELP = `Usage: bin/pr-merge <pr> [--timeout <dur>] [--repo <owner/name>]
  dur: 90s, 30m, 2h or seconds (default 2h) · --repo: the PR's repo (default: lol's own)

Merges the PR (squash, branch deleted) only when its head is green by bin/pr-wait's rule AND
contains the base branch's current tip, so the CI that passed was built on top of the base as it
is now. When the base moved, it runs gh pr update-branch (a merge commit, never a force-push),
waits for green on the new head, and checks again. The merge pins the head that went green
(--match-head-commit): a push meanwhile makes GitHub refuse it.

Exit codes: 0 merged (it prints the merge sha) · 1 not green, conflicts with the base, GitHub
refused, or a merge queue took it (not merged yet) · 2 timed out · 64 bad usage · 75 gh or bun is missing`;

const SCRIPT = 'bin/pr-merge';
/** How often, and how long apart, to read the PR until GitHub shows the updated head. */
const HEAD_TRIES = 10;
const HEAD_PAUSE_MS = 3_000;

/** Merges `pr` within budgetMs; returns the exit code. */
export async function mergePr(deps: Deps, pr: number, budgetMs: number): Promise<number> {
  const start = deps.now();
  const left = (): number => remaining(budgetMs, start, deps.now());
  for (;;) {
    const view = await deps.gh.prView(pr);
    if (view.state === 'MERGED') {
      deps.write(`${SCRIPT}: #${pr} is already merged\n`);
      return EXIT.ok;
    }
    if (view.state !== 'OPEN') throw new ScriptExit(EXIT.red, `${SCRIPT}: #${pr} is ${view.state}`);
    const behind = await deps.gh.behindBy(view.base, view.head);
    if (behind > 0) {
      deps.write(
        `${SCRIPT}: ${view.base} has ${behind} commit(s) that ${view.head.slice(0, 9)} lacks: updating the branch, then waiting for green on the new head\n`,
      );
      await deps.gh.updateBranch(view.url);
      await newHead(deps, pr, view.head);
      continue;
    }
    if (left() <= 0) {
      deps.write(`${SCRIPT}: timed out before #${pr} went green\n`);
      return EXIT.timeout;
    }
    // pr-wait's "merge:" line names this script: here it would only repeat what follows.
    const write = (t: string): void => {
      if (!t.startsWith('  merge: ')) deps.write(t);
    };
    const verdict = { head: '' };
    const code = await waitPr({ ...deps, write }, pr, left(), verdict);
    if (code !== EXIT.ok) return code;
    const green = await deps.gh.prView(pr);
    // Only the head the verdict is of, and only while it still contains the base's tip: a push
    // or a moved base during the wait starts the round again.
    if (green.head !== verdict.head || (await deps.gh.behindBy(green.base, green.head)) > 0)
      continue;
    await deps.gh.merge(green.url, green.head);
    const after = await deps.gh.merged(pr);
    if (after.state !== 'MERGED') {
      // A merge queue (or auto-merge) took it: it lands later, or not at all.
      deps.write(
        `${SCRIPT}: #${pr} queued at head ${green.head}, not merged yet (state ${after.state})\n`,
      );
      return EXIT.red;
    }
    deps.write(
      `${SCRIPT}: #${pr} merged at head ${green.head}: ${after.sha === '' ? 'merge sha not recorded yet' : `merge sha ${after.sha}`}\n`,
    );
    return EXIT.ok;
  }
}

/** Waits until the PR shows a head other than `old`: update-branch returns before GitHub does. */
async function newHead(deps: Deps, pr: number, old: string): Promise<void> {
  for (let i = 0; i < HEAD_TRIES; i++) {
    if ((await deps.gh.prView(pr)).head !== old) return;
    await deps.sleep(HEAD_PAUSE_MS);
  }
  throw new ScriptExit(EXIT.red, `${SCRIPT}: #${pr} still shows head ${old} after update-branch`);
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
    needGh(SCRIPT);
    const timeout = flagString(args, 'timeout') ?? '2h';
    const budget = parseDuration(timeout);
    if (budget === undefined)
      throw usage(`${SCRIPT}: bad --timeout ${timeout} (e.g. 90s, 30m, 2h)`);
    const root = join(import.meta.dir, '..');
    const started = Date.now();
    const left = (): number => remaining(budget, started, Date.now());
    // The review policy comes from the base branch, never from the checkout under review.
    const policy = await basePolicy(
      (argv, o = {}) => run(argv, { ...o, timeoutMs: Math.max(1, left()) }),
      root,
      repo,
    );
    const env = process.env['LOL_REQUIRED_CHECKS'];
    const required =
      env === undefined ? requiredChecks(policy ?? '') : env.split(',').filter((x) => x !== '');
    return mergePr(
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
