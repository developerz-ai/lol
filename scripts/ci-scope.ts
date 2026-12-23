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
  LINT_LEG,
  matrixJson,
} from './lib/ci-scope';
import { type Runner, run } from './lib/exec';
import { EXIT, main } from './lib/exit';
import { Git } from './lib/git';
import { type Leg, parseLegs } from './lib/workflow';

export const HELP = `Usage: bun scripts/ci-scope.ts
CI's changes job: prints three lines for $GITHUB_OUTPUT, nothing else on stdout:
  legs=<JSON>   the legs of .github/workflows/ci.yml this change runs ([] when none)
  why=<text>    why that set
  taken=<url>   on a push to main whose tree is the one its PR's green run graded: that run, and
                legs is the lint leg alone; empty otherwise
With LOL_WARM=true (warm.yml) legs is the other half of a taken verdict: the legs with a cache to fill.
Reads GITHUB_EVENT_NAME, GITHUB_REF, GITHUB_REPOSITORY, LOL_PUSH_BEFORE, LOL_WARM; gh for the PR run.
A path it does not know runs every build leg; an error of its own runs every leg.

Exit codes: 0 always once the workflow's legs are read · 1 ci.yml has no leg`;

export const WORKFLOW = '.github/workflows/ci.yml';

type Env = Readonly<Record<string, string | undefined>>;

/** `gh api <path>` parsed, or undefined on any failure: a shortcut not proven is not taken. */
async function ghJson(runner: Runner, root: string, path: string): Promise<unknown> {
  const r = await runner(['gh', 'api', path], { cwd: root, timeoutMs: 60_000 });
  if (r.code !== 0) return undefined;
  try {
    return JSON.parse(r.stdout) as unknown;
  } catch {
    return undefined;
  }
}

/**
 * CI26: on a push to main, the url of the PR run whose verdict this merge may take, else
 * undefined. All must hold: the push is one commit (before == HEAD^1); its PR's head H contains
 * HEAD^1 (bin/pr-merge lands only an up-to-date head); tree(HEAD) == tree(H); H is the head of
 * that PR alone (the newest run on a head two PRs share may be the other one's, on another base);
 * the newest pull_request run of ci.yml on H succeeded. Then the PR graded this exact tree.
 */
export async function takenVerdict(
  runner: Runner,
  root: string,
  env: Env,
): Promise<string | undefined> {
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
    ? (pulls as { number?: number; merged_at?: string | null; head?: { sha?: string } }[]).find(
        (p) => p.merged_at !== null && p.merged_at !== undefined,
      )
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
  return newest?.status === 'completed' && newest.conclusion === 'success'
    ? newest.html_url
    : undefined;
}

/** The scope of the change in `root` against its base (CI's, or origin/main on a laptop). */
export async function scopeHere(
  runner: Runner,
  root: string,
  legs: readonly Leg[],
  env: Env,
): Promise<CiScope> {
  try {
    const git = new Git(runner, root);
    const base = await git.changeBase(env);
    const read = (p: string): string | undefined => {
      try {
        return readFileSync(join(root, p), 'utf8');
      } catch {
        return undefined;
      }
    };
    return ciScope(legs, {
      event: env['GITHUB_EVENT_NAME'] ?? 'local',
      changed: base === undefined ? undefined : await git.changedFiles(base),
      deleted: base === undefined ? [] : await git.deletedFiles(base),
      sources: await git.sources(),
      gate: gateFiles(read),
    });
  } catch (error) {
    const text = error instanceof Error ? error.message : String(error);
    return everyLeg(legs, `scope failed (${text.split('\n')[0]})`);
  }
}

/**
 * The three $GITHUB_OUTPUT lines. A taken verdict covers the build legs; the lint leg still runs:
 * main's public-tree scan has the private-word list a fork PR's run is never given. `warm` (warm.yml)
 * is the other half: the legs a taken verdict left out that have a cache to fill.
 */
export function outputLines(scope: CiScope, taken: string | undefined, warm = false): string {
  if (warm) {
    const legs = taken === undefined ? [] : scope.legs.filter((c) => isWarmed(c.leg));
    const why =
      taken === undefined ? 'ci.yml builds here itself' : "for main's caches: the verdict is taken";
    return `legs=${matrixJson({ legs, why: '' })}\nwhy=${why}\ntaken=\n`;
  }
  if (taken !== undefined) {
    const lint = scope.legs
      .filter((c) => c.leg.name === LINT_LEG)
      .map((c) => ({ ...c, runs: true }));
    return `legs=${matrixJson({ legs: lint, why: '' })}\nwhy=this tree is the one its PR's green run graded: lint only\ntaken=${taken}\n`;
  }
  return `legs=${matrixJson(scope)}\nwhy=${scope.why.replaceAll('\n', ' ')}\ntaken=\n`;
}

if (import.meta.main) {
  await main(async () => {
    if (process.argv[2] === '-h' || process.argv[2] === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const legs = parseLegs(readFileSync(join(root, WORKFLOW), 'utf8'));
    if (legs.length === 0) {
      process.stderr.write(`ci-scope: no leg in ${WORKFLOW}\n`);
      return EXIT.red;
    }
    const scope = await scopeHere(run, root, legs, process.env);
    const taken = await takenVerdict(run, root, process.env).catch(() => undefined);
    process.stdout.write(outputLines(scope, taken, process.env['LOL_WARM'] === 'true'));
    return EXIT.ok;
  });
}
