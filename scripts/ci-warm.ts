// bun scripts/ci-warm.ts: warm.yml's plan after a push to main. The merge took its PR's verdict and
// built nothing (scripts/ci-scope.ts), and GitHub lets main read no cache of a PR: so the PR's legs
// keep their objects as artifacts, and this says which of them become main's caches. It costs a
// minute where compiling them again took up to 59.

import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { ghJson, type TakenRun, takenRun, WORKFLOW } from './ci-scope';
import { compiles, isWarmed } from './lib/ci-scope';
import { type Runner, run } from './lib/exec';
import { EXIT, main } from './lib/exit';
import { Git } from './lib/git';
import { type Leg, parseLegs } from './lib/workflow';

export const HELP = `Usage: bun scripts/ci-warm.ts
warm.yml's plan: prints three lines for $GITHUB_OUTPUT, nothing else on stdout:
  carry=<JSON>       the merged PR's artifacts that become main's caches ([] when none)
  build=true|false   must main build for its caches: no compiler's artifact is left, the PR came from
                     a fork, or the packages changed, whose archives no artifact holds
  why=<text>         why that
Nothing to do when nothing compiled changed, or ci.yml builds this commit on main itself.
Reads GITHUB_EVENT_NAME, GITHUB_REF, GITHUB_REPOSITORY, GITHUB_SHA, GITHUB_RUN_ID,
GITHUB_RUN_ATTEMPT, LOL_PUSH_BEFORE, DEPS (the hash of vcpkg.json, a part of the keys); gh for the
PR's runs and their artifacts.

Exit codes: 0 always once the workflow's legs are read · 1 ci.yml has no leg`;

type Env = Readonly<Record<string, string | undefined>>;

/** One artifact, the job that takes it, and the cache entry it becomes. */
export interface Carry {
  readonly name: string;
  readonly os: string;
  /** Its name, or the pattern of several that go into one directory. */
  readonly artifact: string;
  readonly run: number;
  readonly path: string;
  readonly key: string;
}

export interface WarmPlan {
  readonly carry: readonly Carry[];
  readonly build: boolean;
  readonly why: string;
}

/** What decides the packages vcpkg builds. */
const PACKAGES = /^(vcpkg(-configuration)?\.json$|vcpkg-ports\/|ci\/triplets\/)/;
const TIDY = /^tidy-\d+$/;
/** ci.yml's macos job, which is no leg: a machine for each half of its tests. */
const MACOS = ['macos-1', 'macos-2'];
/** How many of the PR's runs are asked about, the newest first: its last ones may have had no leg. */
const RUNS = 20;

/** The newest run of the PR that kept each leg's objects; the clang-tidy legs count as one, "tidy":
 * each restores all eight shards of main and of the PR and keeps those with its own new ones, so one
 * leg of the newest run has what the runs before it found. Only a green
 * run, on a commit that was merged, from before the merge: main links and runs what it takes. */
async function kept(
  runner: Runner,
  root: string,
  repo: string,
  pr: TakenRun,
  wanted: ReadonlySet<string>,
): Promise<Map<string, number>> {
  const found = new Map<string, number>();
  const commits = await ghJson(
    runner,
    root,
    `repos/${repo}/pulls/${pr.number}/commits?per_page=100`,
  );
  const merged = new Set(Array.isArray(commits) ? commits.map((c: { sha?: string }) => c.sha) : []);
  const runs = (await ghJson(
    runner,
    root,
    `repos/${repo}/actions/workflows/ci.yml/runs?branch=${encodeURIComponent(pr.branch)}&event=pull_request&status=success&per_page=${RUNS}`,
  )) as
    | {
        workflow_runs?: {
          id: number;
          head_sha?: string;
          conclusion?: string;
          created_at?: string;
          head_repository?: { full_name?: string } | null;
        }[];
      }
    | undefined;
  for (const r of runs?.workflow_runs ?? []) {
    if (found.size === wanted.size) break;
    const { id } = r;
    // A fork may have a branch of this name, and a commit may have been pushed away since.
    if (r.head_repository?.full_name !== repo || !merged.has(r.head_sha)) continue;
    if (r.conclusion !== 'success' || (r.created_at ?? '~') > pr.mergedAt) continue;
    const list = (await ghJson(
      runner,
      root,
      `repos/${repo}/actions/runs/${id}/artifacts?per_page=100`,
    )) as { artifacts?: { name: string; expired?: boolean }[] } | undefined;
    for (const { name, expired } of list?.artifacts ?? []) {
      if (expired === true || !name.startsWith('objects-')) continue;
      const leg = name.slice('objects-'.length);
      const as = TIDY.test(leg) ? 'tidy' : leg;
      if (wanted.has(as) && !found.has(as)) found.set(as, id);
    }
  }
  return found;
}

/** The cache entry of main that leg `name`'s objects become: path and key as ci.yml restores them. */
function carried(name: string, run: number, env: Env): Carry {
  const sha = env['GITHUB_SHA'] ?? '';
  const linux = { name, os: 'ubuntu-24.04', run };
  if (name === 'tidy')
    return {
      ...linux,
      artifact: 'objects-tidy-*',
      path: '~/.cache/lol-tidy',
      key: `tidy-1-main-${sha}${env['GITHUB_RUN_ID'] ?? ''}${env['GITHUB_RUN_ATTEMPT'] ?? ''}`,
    };
  const objects = {
    artifact: `objects-${name}`,
    key: `ccache-${name}-${env['DEPS'] ?? ''}-main-${sha}`,
  };
  return MACOS.includes(name)
    ? { ...linux, ...objects, os: 'macos-15', path: '~/Library/Caches/ccache' }
    : { ...linux, ...objects, path: '~/.cache/ccache' };
}

export async function warmPlan(
  runner: Runner,
  root: string,
  legs: readonly Leg[],
  env: Env,
): Promise<WarmPlan> {
  try {
    const pr = await takenRun(runner, root, env);
    if (pr === undefined) return { carry: [], build: false, why: 'ci.yml builds here itself' };
    const git = new Git(runner, root);
    const changed = [...(await git.changedFiles('HEAD^1')), ...(await git.deletedFiles('HEAD^1'))];
    if (!changed.some(compiles))
      return { carry: [], build: false, why: 'nothing compiled changed: main has every object' };
    const repo = env['GITHUB_REPOSITORY'] ?? '';
    if (pr.from !== repo)
      return { carry: [], build: true, why: `${pr.url} is a fork's: main takes no object of it` };
    const ccaches = legs.filter((l) => isWarmed(l) && !TIDY.test(l.name));
    const wanted = [...ccaches.map((l) => l.name), ...MACOS, 'tidy'];
    const found = await kept(runner, root, repo, pr, new Set(wanted));
    const carry = wanted.flatMap((name) => {
      const id = found.get(name);
      return id === undefined ? [] : [carried(name, id, env)];
    });
    // clang-tidy's results alone fill no compiler's cache.
    if (carry.every((c) => c.name === 'tidy'))
      return { carry, build: true, why: `${pr.url} kept no objects` };
    const packages = changed.find((f) => PACKAGES.test(f));
    return {
      carry,
      build: packages !== undefined,
      why: `the objects of ${pr.branch}${packages === undefined ? '' : `; ${packages}: the packages are built`}`,
    };
  } catch (error) {
    const text = error instanceof Error ? error.message : String(error);
    return { carry: [], build: true, why: `the plan failed (${text.split('\n')[0]})` };
  }
}

export const outputLines = ({ carry, build, why }: WarmPlan): string =>
  `carry=${JSON.stringify(carry)}\nbuild=${build}\nwhy=${why.replaceAll('\n', ' ')}\n`;

if (import.meta.main) {
  await main(async () => {
    if (process.argv[2] === '-h' || process.argv[2] === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const legs = parseLegs(readFileSync(join(root, WORKFLOW), 'utf8'));
    if (legs.length === 0) {
      process.stderr.write(`ci-warm: no leg in ${WORKFLOW}\n`);
      return EXIT.red;
    }
    process.stdout.write(outputLines(await warmPlan(run, root, legs, process.env)));
    return EXIT.ok;
  });
}
