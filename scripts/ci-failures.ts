// bin/ci-failures [<pr>|--run <id>]: why CI is red, per failed job: its bin/check stage, the cause
// lines from its log, whether a re-run can fix it, and the bin/ci leg that reproduces it locally.
// --rerun-infra re-runs a run whose every failure is infra, once GitHub lets it (the run ended).

import { existsSync, mkdirSync, readFileSync, renameSync, rmSync } from 'node:fs';
import { join, relative } from 'node:path';
import { CI_SCRIPT_JOBS, WORKFLOW } from './ci';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs } from './lib/args';
import { Causes, classify, cleanLine, type JobClass } from './lib/ci-log';
import { run } from './lib/exec';
import { EXIT, main, refuse, ScriptExit, usage } from './lib/exit';
import { Gh, type JobInfo, type RunInfo } from './lib/gh';
import { eachLine } from './lib/log';
import { parseLegs } from './lib/workflow';

export const HELP = `Usage: bin/ci-failures [<pr> | --run <id>] [--rerun-infra] [--json] [--repo <owner/name>]

Every failed or cancelled job of the newest run of each workflow on the PR's head (no argument:
the checked-out branch's PR), or of one run:
  <job> · <class> · repro: bin/ci <leg>
    bin/check: <stage> is red after …
    the cause, deduped, at most 40 lines: compiler and clang-tidy errors (file:line: message),
    Catch2 FAILED blocks (assertion and expansion), ctest's failed list, sanitizer reports (the
    report line, three frames, SUMMARY), bin/setup missing: lines, the exit code
    log: tmp/lol/ci-failures/<run>/<job>.log    (downloaded once; colour and timestamps stripped)
Classes: code (the change) · setup (a tool missing on the runner, exit 75: a re-run will not fix
it) · infra (never ran, cancelled without a failing step, the runner lost, a network or registry
fetch failed while nothing compiled or tested red: a re-run can pass).
  --run <id>      one run instead of the PR's
  --rerun-infra   when every failed job is infra: wait for the run to end (gh run watch), read
                  its jobs again, then gh run rerun <id> --failed; refused when any is code or setup
  --json          [{run, workflow, job, name, conclusion, class, why, stage, cause, repro, log}]
  --repo <o/n>    the repo (default: lol's own; the bin/ wrapper runs from lol's root); with it,
                  give <pr> or --run: the checked-out branch is lol's

Exit codes: 0 no failed job · 1 a code or setup failure (or a gh call failed) · 3 infra only (with
--rerun-infra: the re-run started) · 64 bad usage · 75 gh or bun is missing`;

const FAILED = new Set(['failure', 'cancelled', 'timed_out', 'startup_failure']);
/** ci.yml's aggregate job: red whenever a job it needs is red, so it says nothing of its own. */
const AGGREGATE = 'check';

export interface Failure {
  readonly run: string;
  readonly workflow: string;
  readonly job: string;
  readonly name: string;
  readonly conclusion: string;
  readonly class: JobClass;
  readonly why: string;
  readonly stage: string;
  readonly cause: readonly string[];
  readonly repro: string;
  readonly log: string;
}

/** The local command that runs what a CI job runs, from bin/ci's legs; '' when there is none. */
export function reproFor(job: string, legs: readonly string[], pr: number | undefined): string {
  const leg = /^bin\/check \((.+)\)$/.exec(job)?.[1];
  if (leg !== undefined && legs.includes(leg)) return `bin/ci ${leg}`;
  if (CI_SCRIPT_JOBS[job] === undefined) return '';
  return job === 'revert-guard' && pr !== undefined ? `bin/ci ${job} ${pr}` : `bin/ci ${job}`;
}

export interface Deps {
  readonly gh: Gh;
  /** Where the logs go: tmp/lol/ci-failures/ in the repo. */
  readonly dir: string;
  /** What paths are printed relative to. */
  readonly root: string;
  readonly legs: readonly string[];
  readonly write: (text: string) => void;
}

/** One job's log, downloaded once into <dir>/<run>/<job>.log, clean; its cause read on the way. */
async function readJob(deps: Deps, r: RunInfo, j: JobInfo, pr?: number): Promise<Failure> {
  const runDir = join(deps.dir, r.id);
  const file = join(runDir, `${j.id}.log`);
  const causes = new Causes();
  if (!existsSync(file)) {
    mkdirSync(runDir, { recursive: true });
    const raw = `${file}.raw`;
    const part = `${file}.part`;
    try {
      try {
        await deps.gh.jobLog(j.id, raw);
      } catch (error) {
        // An expired or missing log hides this job's cause, not the other jobs'.
        if (!(error instanceof ScriptExit) || error.code !== EXIT.red) throw error;
        causes.push(`##[error]log unavailable: ${error.message}`);
        return failure(deps, r, j, causes, '', pr);
      }
      const out = Bun.file(part).writer();
      await eachLine(raw, (line) => {
        out.write(`${cleanLine(line)}\n`);
        causes.push(line);
      });
      await out.end();
      // Complete or absent: a log cut by an error or a Ctrl-C is never read as the job's.
      renameSync(part, file);
    } finally {
      rmSync(raw, { force: true });
      rmSync(part, { force: true });
    }
  } else await eachLine(file, (line) => causes.push(line));
  return failure(deps, r, j, causes, relative(deps.root, file), pr);
}

function failure(
  deps: Deps,
  r: RunInfo,
  j: JobInfo,
  causes: Causes,
  log: string,
  pr: number | undefined,
): Failure {
  const verdict = classify(j, causes);
  return {
    run: r.id,
    workflow: r.workflow,
    job: j.id,
    name: j.name,
    conclusion: j.conclusion,
    class: verdict.class,
    why: verdict.why,
    stage: causes.stage,
    cause: causes.lines(),
    repro: reproFor(j.name, deps.legs, pr),
    log,
  };
}

/** The failed jobs of a run, the aggregate left out when another job explains it. */
async function failuresOf(deps: Deps, r: RunInfo, pr?: number): Promise<Failure[]> {
  const failed = (await deps.gh.jobsOf(r.id)).filter((j) => FAILED.has(j.conclusion));
  const own = failed.filter((j) => !(j.name === AGGREGATE && failed.length > 1));
  const out: Failure[] = [];
  for (const j of own) out.push(await readJob(deps, r, j, pr));
  return out;
}

const show = (f: Failure): string => {
  const head = `${f.name} (${f.workflow}) · ${f.class}${f.class === 'code' ? '' : ` (${f.why})`} · repro: ${f.repro || '-'}`;
  const stage = f.stage === '' ? [] : [f.stage];
  return `${[head, ...[...stage, ...f.cause].map((l) => `  ${l}`), `  log: ${f.log || '-'}`].join('\n')}\n`;
};

const tally = (all: readonly Failure[]): string => {
  const n = (c: JobClass) => all.filter((f) => f.class === c).length;
  return `${all.length} failed job(s): ${n('code')} code, ${n('setup')} setup, ${n('infra')} infra`;
};

export interface Target {
  readonly pr?: number;
  readonly run?: string;
}

export async function ciFailures(
  deps: Deps,
  target: Target,
  options: { json: boolean; rerunInfra: boolean },
): Promise<number> {
  let runs: RunInfo[];
  let where: string;
  let pr = target.pr;
  if (target.run !== undefined) {
    runs = [await deps.gh.runInfo(target.run)];
    where = `run ${target.run}`;
  } else {
    pr = target.pr ?? (await deps.gh.currentPr());
    const view = await deps.gh.prView(pr);
    runs = await deps.gh.runsOf(view.head);
    where = `#${pr} at ${view.head.slice(0, 9)}`;
  }
  const failures: Failure[] = [];
  for (const r of runs) failures.push(...(await failuresOf(deps, r, pr)));
  const blocking = failures.filter((f) => f.class !== 'infra');
  const code = failures.length === 0 ? EXIT.ok : blocking.length > 0 ? EXIT.red : EXIT.infra;
  if (options.json) deps.write(`${JSON.stringify(failures, null, 2)}\n`);
  else for (const f of failures) deps.write(show(f));
  const summary = `bin/ci-failures: ${where}: ${tally(failures)}`;
  if (!options.rerunInfra || failures.length === 0) {
    if (!options.json) deps.write(`${summary}\n`);
    return code;
  }
  if (blocking.length > 0) {
    deps.write(
      `${summary}; --rerun-infra refused: ${blocking.map((f) => `${f.name} is ${f.class}`).join(', ')}\n`,
    );
    return EXIT.red;
  }
  // GitHub refuses a re-run while the run is going: wait for its end with gh's own watch, then
  // read its jobs again (a job still running could have failed for real meanwhile).
  for (const r of runs.filter((x) => failures.some((f) => f.run === x.id))) {
    if (r.status !== 'completed') {
      deps.write(`bin/ci-failures: waiting for run ${r.id} (${r.workflow}) to end\n`);
      await deps.gh.watchRun(r.id, join(deps.dir, r.id, 'watch.log'));
      const after = await failuresOf(deps, r, pr);
      const now = after.filter((f) => f.class !== 'infra');
      if (now.length > 0) {
        for (const f of now) deps.write(show(f));
        deps.write(
          `bin/ci-failures: run ${r.id} ended with ${now.map((f) => `${f.name} ${f.class}`).join(', ')}: no re-run\n`,
        );
        return EXIT.red;
      }
    }
    await deps.gh.rerunFailed(r.id);
    deps.write(`bin/ci-failures: re-running the failed jobs of run ${r.id} (${r.workflow})\n`);
  }
  deps.write(`${summary}; re-run started\n`);
  return EXIT.infra;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['rerun-infra', 'json']);
    onlyFlags(args, ['run', 'rerun-infra', 'json', 'repo']);
    const repo = flagRepo(args);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const runId = flagString(args, 'run');
    if (args.positional.length > 1 || (runId !== undefined && args.positional.length > 0))
      throw usage(HELP);
    if (runId !== undefined && !/^\d+$/.test(runId))
      throw usage(`bin/ci-failures: --run wants a run id, not ${runId}`);
    const text = args.positional[0];
    const pr = text === undefined ? undefined : Number(text.replace(/^#/, ''));
    if (pr !== undefined && (!Number.isInteger(pr) || pr <= 0)) throw usage(HELP);
    if (repo !== undefined && pr === undefined && runId === undefined)
      throw usage('bin/ci-failures: --repo needs a <pr> or a --run <id>');
    if (Bun.which('gh') === null)
      throw refuse('bin/ci-failures: gh not found: install the GitHub CLI');
    const root = join(import.meta.dir, '..');
    const legs = parseLegs(readFileSync(join(root, WORKFLOW), 'utf8')).map((l) => l.name);
    return ciFailures(
      {
        gh: new Gh(run, root, undefined, repo),
        dir: join(root, 'tmp/lol/ci-failures'),
        root,
        legs,
        write: (t) => process.stdout.write(t),
      },
      {
        ...(pr === undefined ? {} : { pr }),
        ...(runId === undefined ? {} : { run: runId }),
      },
      { json: flagBool(args, 'json'), rerunInfra: flagBool(args, 'rerun-infra') },
    );
  });
}
