// bun scripts/ci-scope.ts: CI's `changes` job. Prints which legs of .github/workflows/ci.yml this
// change runs (scripts/lib/ci-scope.ts decides, as `bin/ci --list` does on a laptop), and on a push
// to main whether the merge may take its PR's verdict. It fails closed: any error of its own runs
// every leg.

import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import {
  type CiScope,
  ciScope,
  everyLeg,
  gateFiles,
  isWarmed,
  legsJson,
  type Matrices,
  macosJob,
  macosJson,
  matrices,
  without,
} from './lib/ci-scope';
import { type Runner, run } from './lib/exec';
import { EXIT, main } from './lib/exit';
import { Git } from './lib/git';
import { isNightly } from './lib/scope';
import { type Leg, parseLegs, parseMacosLegs, parseWebLegs } from './lib/workflow';

export const HELP = `Usage: bun scripts/ci-scope.ts
CI's changes job: prints six lines for $GITHUB_OUTPUT, nothing else on stdout:
  legs=<JSON>     the legs of .github/workflows/ci.yml this change runs ([] when none)
  web=<JSON>      the legs of web/'s gate it runs: all of them, or []
  macos=<JSON>    macOS's machines it runs
  objects=<JSON>  {"<leg>": <run>}: the branch's own run that kept the newest objects of each leg
  why=<text>      why that set
  taken=<url>     on a push to main whose tree is the one its PR's green run graded: that run, and
                  legs, web and macos are []; empty otherwise
With LOL_WARM=true (warm.yml) legs and macos are the other half of a taken verdict: what has a cache
to fill; web is [].
Reads GITHUB_EVENT_NAME, GITHUB_REF, GITHUB_SHA, GITHUB_BASE_REF, GITHUB_HEAD_REF,
GITHUB_REPOSITORY, LOL_HEAD_REPO, LOL_PUSH_BEFORE, LOL_WARM; gh for the PR's runs.
On a later push to a PR the change is what came after the head its last green run graded.
A run by hand on a branch leaves out what its PR's run on the same commit grades; for that run's list
of jobs it waits up to three minutes.
A path it does not know runs every build leg; an error of its own runs every leg.

Exit codes: 0 always once the workflow's legs are read · 1 ci.yml has no leg, no web leg or no
macOS machine`;

export const WORKFLOW = '.github/workflows/ci.yml';

type Env = Readonly<Record<string, string | undefined>>;

/** `gh api <path>` parsed, or undefined on any failure: a shortcut not proven is not taken. */
export async function ghJson(runner: Runner, root: string, path: string): Promise<unknown> {
  const r = await runner(['gh', 'api', path], { cwd: root, timeoutMs: 60_000 });
  if (r.code !== 0) return undefined;
  try {
    return JSON.parse(r.stdout) as unknown;
  } catch {
    return undefined;
  }
}

/** A merge on main that takes its PR's verdict: the run, and the PR as scripts/ci-warm.ts needs it. */
export interface TakenRun {
  readonly url: string;
  readonly number: number;
  readonly branch: string;
  /** The repository the PR came from: another one is a fork. */
  readonly from: string;
  readonly mergedAt: string;
}

/**
 * CI26: on a push to main, the PR run whose verdict this merge may take, else
 * undefined. All must hold: the push is one commit (before == HEAD^1); its PR's head H contains
 * HEAD^1 (bin/pr-merge lands only an up-to-date head); tree(HEAD) == tree(H); H is the head of
 * that PR alone (the newest run on a head two PRs share may be the other one's, on another base);
 * the newest pull_request run of ci.yml on H succeeded. Then the PR graded this exact tree.
 */
export async function takenRun(
  runner: Runner,
  root: string,
  env: Env,
): Promise<TakenRun | undefined> {
  const repo = env['GITHUB_REPOSITORY'] ?? '';
  if (env['GITHUB_EVENT_NAME'] !== 'push' || env['GITHUB_REF'] !== 'refs/heads/main' || repo === '')
    return undefined;
  const rev = async (spec: string): Promise<string> =>
    (await runner(['git', 'rev-parse', '--verify', '--quiet', spec], { cwd: root })).stdout.trim();
  const head = await rev('HEAD');
  const parent = await rev('HEAD^1');
  const tree = await rev('HEAD^{tree}');
  if (head === '' || parent === '' || tree === '' || env['LOL_PUSH_BEFORE'] !== parent)
    return undefined;
  const pulls = await ghJson(runner, root, `repos/${repo}/commits/${head}/pulls`);
  const pr = Array.isArray(pulls)
    ? (
        pulls as {
          number?: number;
          merged_at?: string | null;
          head?: { sha?: string; ref?: string; repo?: { full_name?: string } | null };
        }[]
      ).find((p) => p.merged_at !== null && p.merged_at !== undefined)
    : undefined;
  const h = pr?.head?.sha ?? '';
  if (!/^[0-9a-f]{40}$/.test(h)) return undefined;
  const sharing = await ghJson(runner, root, `repos/${repo}/commits/${h}/pulls`);
  if (
    !Array.isArray(sharing) ||
    sharing.length !== 1 ||
    (sharing[0] as { number?: number }).number !== pr?.number
  )
    return undefined;
  const commit = (await ghJson(runner, root, `repos/${repo}/git/commits/${h}`)) as
    | { tree?: { sha?: string } }
    | undefined;
  if (commit?.tree?.sha !== tree) return undefined;
  const compare = (await ghJson(runner, root, `repos/${repo}/compare/${parent}...${h}`)) as
    | { status?: string }
    | undefined;
  if (compare?.status !== 'ahead' && compare?.status !== 'identical') return undefined;
  const runs = (await ghJson(
    runner,
    root,
    `repos/${repo}/actions/workflows/ci.yml/runs?head_sha=${h}&event=pull_request&per_page=1`,
  )) as
    | { workflow_runs?: { status?: string; conclusion?: string; html_url?: string }[] }
    | undefined;
  const newest = runs?.workflow_runs?.[0];
  if (newest?.status !== 'completed' || newest.conclusion !== 'success') return undefined;
  if (newest.html_url === undefined || pr?.number === undefined) return undefined;
  return {
    url: newest.html_url,
    number: pr.number,
    branch: pr.head?.ref ?? '',
    from: pr.head?.repo?.full_name ?? '',
    mergedAt: pr.merged_at ?? '',
  };
}

/** takenRun's url. */
export const takenVerdict = async (
  runner: Runner,
  root: string,
  env: Env,
): Promise<string | undefined> => (await takenRun(runner, root, env))?.url;

/** Does `newer` have every commit of `older`? */
async function contains(
  runner: Runner,
  root: string,
  repo: string,
  older: string,
  newer: string,
): Promise<boolean> {
  const r = await ghJson(runner, root, `repos/${repo}/compare/${older}...${newer}`);
  const status = (r as { status?: string } | undefined)?.status;
  return status === 'ahead' || status === 'identical';
}

/** Had the PR the base it has now from the start? A run from before graded another merge. */
async function keptItsBase(
  runner: Runner,
  root: string,
  repo: string,
  pr: string | number,
): Promise<boolean> {
  const events = await ghJson(runner, root, `repos/${repo}/issues/${pr}/events?per_page=100`);
  // 100 events may be not all of them.
  if (!Array.isArray(events) || events.length >= 100) return false;
  return !(events as { event?: string }[]).some((e) => e.event === 'base_ref_changed');
}

/** How many green runs of the PR are asked about: an older one holds an older main. */
const EARLIER_RUNS = 5;

/**
 * On a later push to a PR: the newest green run on an earlier head of it that answered for this
 * tree but for what was pushed since, else undefined. All must hold: the PR is one into main from
 * this repository, and never had another base; the earlier head h contains this run's base (HEAD^1),
 * so what its run graded was h's own tree, whatever main was then; this head (HEAD^2) contains h; h
 * is the head of this PR alone; a pull_request run of ci.yml on h succeeded.
 */
export async function gradedBefore(
  runner: Runner,
  root: string,
  env: Env,
): Promise<{ readonly head: string; readonly url: string } | undefined> {
  const repo = env['GITHUB_REPOSITORY'] ?? '';
  const branch = env['GITHUB_HEAD_REF'] ?? '';
  const pr = /^refs\/pull\/(\d+)\/merge$/.exec(env['GITHUB_REF'] ?? '')?.[1];
  if (env['GITHUB_EVENT_NAME'] !== 'pull_request' || env['GITHUB_BASE_REF'] !== 'main')
    return undefined;
  if (repo === '' || branch === '' || pr === undefined) return undefined;
  const rev = async (spec: string): Promise<string> =>
    (await runner(['git', 'rev-parse', '--verify', '--quiet', spec], { cwd: root })).stdout.trim();
  const base = await rev('HEAD^1');
  const head = await rev('HEAD^2');
  if (base === '' || head === '') return undefined;
  const list = (await ghJson(
    runner,
    root,
    `repos/${repo}/actions/workflows/ci.yml/runs?branch=${encodeURIComponent(branch)}&event=pull_request&status=success&per_page=${EARLIER_RUNS}`,
  )) as
    | {
        workflow_runs?: {
          head_sha?: string;
          html_url?: string;
          conclusion?: string;
          head_repository?: { full_name?: string };
        }[];
      }
    | undefined;
  for (const run of list?.workflow_runs ?? []) {
    const h = run.head_sha ?? '';
    if (!/^[0-9a-f]{40}$/.test(h) || run.html_url === undefined) continue;
    if (run.conclusion !== 'success' || run.head_repository?.full_name !== repo) continue;
    if (!(await contains(runner, root, repo, base, h))) continue;
    if (!(await contains(runner, root, repo, h, head))) continue;
    const sharing = await ghJson(runner, root, `repos/${repo}/commits/${h}/pulls`);
    if (!Array.isArray(sharing) || sharing.length !== 1) return undefined;
    if (String((sharing[0] as { number?: number }).number) !== pr) return undefined;
    if (!(await keptItsBase(runner, root, repo, pr))) return undefined;
    const fetched = await runner(['git', 'fetch', '--quiet', '--depth=1', 'origin', h], {
      cwd: root,
      timeoutMs: 60_000,
    });
    return fetched.code === 0 ? { head: h, url: run.html_url } : undefined;
  }
  return undefined;
}

/** The branch a run by hand is on, unless it is main. */
const branchByHand = (env: Env): string | undefined => {
  const branch = /^refs\/heads\/(.+)$/.exec(env['GITHUB_REF'] ?? '')?.[1];
  return env['GITHUB_EVENT_NAME'] === 'workflow_dispatch' && branch !== 'main' ? branch : undefined;
};

/** A run of the PR beside this one, and the jobs in it that are green or go on. */
export interface Beside {
  readonly url: string;
  readonly jobs: ReadonlySet<string>;
}

/** Started with the push, a run by hand is there some seconds before the PR's: three minutes. */
const BESIDE_POLLS = 18;
const BESIDE_POLL_MS = 10_000;

/**
 * For a run by hand on a branch: the run of its pull request that grades this commit too, else
 * undefined, and then everything runs here. All must hold: one open PR has this branch as its head,
 * into main and never into another; the commit has every one of main's, so the merge that run grades
 * has the very files of this one; the newest pull_request run on it is neither red nor cancelled.
 * What it grades is known once its own `changes` job has ended. ci/release-preflight.sh asks later
 * how each of those jobs ended.
 */
export async function gradedBeside(
  runner: Runner,
  root: string,
  env: Env,
  sleep: (ms: number) => Promise<void> = Bun.sleep,
): Promise<Beside | undefined> {
  const repo = env['GITHUB_REPOSITORY'] ?? '';
  const sha = env['GITHUB_SHA'] ?? '';
  const branch = branchByHand(env);
  if (repo === '' || sha === '' || branch === undefined) return undefined;
  const from = encodeURIComponent(branch);
  const open = (await ghJson(
    runner,
    root,
    `repos/${repo}/pulls?head=${repo.split('/')[0]}:${from}&state=open&per_page=2`,
  )) as { number: number; base?: { ref?: string } }[] | undefined;
  const pr = Array.isArray(open) && open.length === 1 ? open[0] : undefined;
  if (pr?.base?.ref !== 'main') return undefined;
  if (!(await contains(runner, root, repo, 'main', sha))) return undefined;
  if (!(await keptItsBase(runner, root, repo, pr.number))) return undefined;
  for (let asked = 0; asked < BESIDE_POLLS; asked++) {
    if (asked > 0) await sleep(BESIDE_POLL_MS);
    const runs = (await ghJson(
      runner,
      root,
      `repos/${repo}/actions/workflows/ci.yml/runs?head_sha=${sha}&branch=${from}&event=pull_request&per_page=1`,
    )) as
      | {
          workflow_runs?: { id: number; status: string; conclusion?: string; html_url: string }[];
        }
      | undefined;
    const newest = runs?.workflow_runs?.[0];
    if (newest === undefined) continue;
    if (newest.status === 'completed' && newest.conclusion !== 'success') return undefined;
    const list = (await ghJson(
      runner,
      root,
      `repos/${repo}/actions/runs/${newest.id}/jobs?per_page=100`,
    )) as { jobs?: { name: string; status: string; conclusion: string | null }[] } | undefined;
    const all = list?.jobs ?? [];
    // GitHub lists a matrix's jobs a moment after the job they waited for has ended, and a matrix that
    // is empty as one skipped job.
    if (!all.some((j) => j.name === 'changes' && j.conclusion === 'success')) continue;
    if (!all.some((j) => j.name.startsWith('bin/check ('))) continue;
    const good = all.filter((j) => j.conclusion === 'success' || j.status !== 'completed');
    return { url: newest.html_url, jobs: new Set(good.map((j) => j.name)) };
  }
  return undefined;
}

/** How many of the branch's runs are asked for objects: a push of prose alone has no leg. */
const OBJECT_RUNS = 10;

/**
 * For each leg the newest run of this branch that kept its objects (ci.yml's `objects-<leg>`
 * artifacts), red and cancelled ones too: a half-filled ccache is still a start. Never a fork's, whose
 * branch may have the same name. Empty for main, which has caches, and for a fork's pull request.
 */
export async function branchObjects(
  runner: Runner,
  root: string,
  env: Env,
): Promise<Readonly<Record<string, number>>> {
  const repo = env['GITHUB_REPOSITORY'] ?? '';
  const own = env['GITHUB_EVENT_NAME'] === 'pull_request' && env['LOL_HEAD_REPO'] === repo;
  const branch = own ? env['GITHUB_HEAD_REF'] : branchByHand(env);
  if (repo === '' || branch === undefined) return {};
  const runs = (await ghJson(
    runner,
    root,
    `repos/${repo}/actions/workflows/ci.yml/runs?branch=${encodeURIComponent(branch)}&per_page=${OBJECT_RUNS}`,
  )) as
    | { workflow_runs?: { id: number; head_repository?: { full_name?: string } | null }[] }
    | undefined;
  const ours = (runs?.workflow_runs ?? []).filter((r) => r.head_repository?.full_name === repo);
  const kept = await Promise.all(
    ours.map(async ({ id }) => {
      const list = (await ghJson(
        runner,
        root,
        `repos/${repo}/actions/runs/${id}/artifacts?per_page=100`,
      )) as { artifacts?: { name: string; expired?: boolean }[] } | undefined;
      const names = (list?.artifacts ?? []).filter((a) => a.expired !== true).map((a) => a.name);
      return names.flatMap((name) => {
        const leg = /^objects-(?!tidy-)(.+)$/.exec(name)?.[1];
        return leg === undefined ? [] : [[leg, id] as const];
      });
    }),
  );
  return Object.fromEntries(kept.reverse().flat()); // the newest run's last: it stays
}

/**
 * The scope of the change in `root` against its base: CI's, on a later push to a PR the head its
 * last green run graded (gradedBefore), or origin/main on a laptop.
 */
export async function scopeHere(
  runner: Runner,
  root: string,
  legs: readonly Leg[],
  env: Env,
): Promise<CiScope> {
  try {
    const git = new Git(runner, root);
    const graded = await gradedBefore(runner, root, env);
    const base = graded?.head ?? (await git.changeBase(env));
    const read = (p: string): string | undefined => {
      try {
        return readFileSync(join(root, p), 'utf8');
      } catch {
        return undefined;
      }
    };
    const scope = ciScope(legs, {
      event: env['GITHUB_EVENT_NAME'] ?? 'local',
      changed: base === undefined ? undefined : await git.changedFiles(base),
      deleted: base === undefined ? [] : await git.deletedFiles(base),
      sources: await git.sources(),
      gate: gateFiles(read),
    });
    return graded === undefined ? scope : { ...scope, why: `${scope.why}; since ${graded.url}` };
  } catch (error) {
    const text = error instanceof Error ? error.message : String(error);
    return everyLeg(legs, `scope failed (${text.split('\n')[0]})`, isNightly(env));
  }
}

/** What GitHub says of the runs before this one and beside it. */
export interface Found {
  /** takenVerdict's: it covers every leg here. The lint job still runs: main's public-tree scan has
   * the private-word list a fork PR's run is never given. */
  readonly taken?: string | undefined;
  readonly beside?: Beside | undefined;
  readonly objects?: Readonly<Record<string, number>>;
  /** warm.yml asks for the other half of a taken verdict: the legs it left out that have a cache. */
  readonly warm?: boolean;
}

/** The six $GITHUB_OUTPUT lines. */
export function outputLines(
  scope: CiScope,
  others: Omit<Matrices, 'legs'>,
  { taken, beside, objects = {}, warm = false }: Found = {},
): string {
  const lines = (m: Matrices, why: string, from = ''): string =>
    [
      `legs=${legsJson(m.legs)}`,
      `web=${JSON.stringify(m.web)}`,
      `macos=${macosJson(m.macos)}`,
      `objects=${JSON.stringify(objects)}`,
      `why=${why.replaceAll('\n', ' ')}`,
      `taken=${from}\n`,
    ].join('\n');
  const none: Matrices = { legs: [], web: [], macos: [] };
  const all = matrices(scope, others);
  if (warm) {
    if (taken === undefined) return lines(none, 'ci.yml builds here itself');
    const cached = { ...all, legs: all.legs.filter(isWarmed), web: [] };
    return lines(cached, "for main's caches: the verdict is taken");
  }
  if (taken !== undefined)
    return lines(none, "this tree is the one its PR's green run graded: lint only", taken);
  if (beside === undefined) return lines(all, scope.why);
  const rest = without(all, beside.jobs);
  const left = [
    ...all.legs.filter((l) => !rest.legs.includes(l)).map((l) => l.name),
    ...all.web.filter((l) => !rest.web.includes(l)).map((l) => l.name),
    ...all.macos.filter((l) => !rest.macos.includes(l)).map(macosJob),
  ];
  return lines(rest, `${scope.why} but what ${beside.url} grades: ${left.join(', ') || 'none'}`);
}

if (import.meta.main) {
  await main(async () => {
    if (process.argv[2] === '-h' || process.argv[2] === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
    const legs = parseLegs(workflow);
    const others = { web: parseWebLegs(workflow), macos: parseMacosLegs(workflow) };
    if (legs.length === 0 || others.web.length === 0 || others.macos.length === 0) {
      process.stderr.write(`ci-scope: no leg, no web leg or no macOS machine in ${WORKFLOW}\n`);
      return EXIT.red;
    }
    const scope = await scopeHere(run, root, legs, process.env);
    const found: Found = {
      taken: await takenVerdict(run, root, process.env).catch(() => undefined),
      beside: await gradedBeside(run, root, process.env).catch(() => undefined),
      objects: await branchObjects(run, root, process.env).catch(() => ({})),
      warm: process.env['LOL_WARM'] === 'true',
    };
    process.stdout.write(outputLines(scope, others, found));
    return EXIT.ok;
  });
}
