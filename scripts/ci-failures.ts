// bin/ci-failures [<pr>|--run <id>]: why CI is red, per failed job: its bin/check stage, the cause
// lines from its log, whether a re-run can fix it, and the bin/ci leg that reproduces it locally.
// --rerun-infra re-runs a run whose every failure is infra, once GitHub lets it (the run ended).

import { randomUUID } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, renameSync, rmSync } from 'node:fs';
import { join, relative } from 'node:path';
import { CI_SCRIPT_JOBS, WORKFLOW } from './ci';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs } from './lib/args';
import { Causes, classify, cleanLine, type JobClass } from './lib/ci-log';
import { run } from './lib/exec';
import { EXIT, main, refuse, ScriptExit, usage } from './lib/exit';
import { Gh, type JobInfo, type RunInfo } from './lib/gh';
import { eachLine } from './lib/log';
import { printable } from './lib/terminal';
import { parseLegs } from './lib/workflow';

export const HELP = `Usage: bin/ci-failures [<pr> | --run <id>] [--rerun-infra] [--json] [--repo <owner/name>]

Every failed or cancelled job of the newest run of each workflow on the PR's head (no argument:
the checked-out branch's PR), or of one run:
  <job> · <class> · repro: bin/ci <leg>
    bin/check: <stage> is red after …
    the cause, deduped, at most 40 lines: compiler and clang-tidy errors (file:line: message),
    Catch2 FAILED blocks (assertion and expansion), ctest's failed list, sanitizer reports (the
    report line, three frames, SUMMARY), bin/setup missing: lines, the exit code
    log: tmp/lol/ci-failures/<run>-<attempt>/<job>.log   (downloaded once, colour, controls and
    timestamps stripped; nothing there is deleted automatically: remove tmp/lol/ci-failures/ by
    hand, bin/doctor reports what tmp/ holds)
Classes, from the job's steps: setup (bin/setup or bin/check refused, exit 75: a re-run will not
install the tool) · infra, only while the log shows no compile, test or sanitizer failure (the
job never ran, no step failed: cancelled or the runner lost, or the failed step prepares the job:
checkout, cache, install, bin/setup; a re-run can pass) · code (anything else: a build or test
step's failure, whatever its log says about the network). A job whose log cannot be read says
"log unavailable" and is never re-run.
  --run <id>      one run instead of the PR's
  --rerun-infra   when every failed job is infra: wait for every run of the head to end (gh run
                  watch), read all jobs again, then gh run rerun <id> --failed; refused when any
                  job is code, setup or unreadable
  --json          stdout is only [{run, workflow, job, name, conclusion, class, why, stage, cause,
                  repro, log, readable, evidence}], printed once from the final state (after the
                  watch with --rerun-infra); the summary and progress go to stderr
  --repo <o/n>    the repo (default: lol's own; the bin/ wrapper runs from lol's root); with it,
                  give <pr> or --run: the checked-out branch is lol's

Exit codes: 0 no failed job · 1 a code or setup failure (or a gh call failed) · 3 infra only (with
--rerun-infra: the re-run started) · 64 bad usage · 75 gh or bun is missing`;

const FAILED = new Set(['failure', 'cancelled', 'timed_out', 'startup_failure']);
/**
 * lol's ci.yml aggregate job: red whenever a job it needs is red. Left out only in lol's own
 * workflow, beside another failed job, when it failed as code with no failure of its own in the
 * log: a setup or unreadable one stays, and so stays in the re-run decision.
 */
const AGGREGATE = { workflow: '.github/workflows/ci.yml', job: 'check' };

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
  /** false: the log could not be read, so nothing is known of the cause and no re-run is safe. */
  readonly readable: boolean;
  /** A compile, test or sanitizer failure is in the log. */
  readonly evidence: boolean;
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
  /** The repo is another than lol (--repo): its jobs have no bin/ci leg and no lol aggregate. */
  readonly otherRepo?: boolean;
  /** stdout: the report (pure JSON with --json). */
  readonly write: (text: string) => void;
  /** stderr: progress and refusals, so --json stays parseable. */
  readonly note: (text: string) => void;
}

/**
 * One job's log, downloaded once into <dir>/<run>/<job>.log, clean; its cause read on the way.
 * Each invocation writes its own temporary files and publishes the log with one atomic rename, so
 * two at once never read or remove each other's half.
 */
async function readJob(deps: Deps, r: RunInfo, j: JobInfo, pr?: number): Promise<Failure> {
  const runDir = join(deps.dir, `${r.id}-${r.attempt}`);
  const file = join(runDir, `${j.id}.log`);
  const causes = new Causes();
  if (!existsSync(file)) {
    mkdirSync(runDir, { recursive: true });
    const own = `${file}.${process.pid}-${randomUUID()}`;
    const raw = `${own}.raw`;
    const part = `${own}.part`;
    try {
      try {
        await deps.gh.jobLog(j.id, raw);
      } catch (error) {
        // An expired or failed log read hides this job's cause, not the other jobs': it is
        // reported as unreadable, never read as evidence of anything.
        if (!(error instanceof ScriptExit) || error.code !== EXIT.red) throw error;
        return failure(
          deps,
          r,
          j,
          new Causes(),
          '',
          pr,
          `log unavailable: ${printable(error.message)}`,
        );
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
  unreadable?: string,
): Failure {
  const verdict = classify(j, causes);
  return {
    run: r.id,
    workflow: r.workflow,
    job: j.id,
    name: j.name,
    conclusion: j.conclusion,
    class: verdict.class,
    why: unreadable ?? verdict.why,
    stage: causes.stage,
    cause: causes.lines(),
    repro: deps.otherRepo === true ? '' : reproFor(j.name, deps.legs, pr),
    log,
    readable: unreadable === undefined,
    evidence: causes.evidence,
  };
}

/** The failed jobs of a run; lol's aggregate left out when another job explains it. */
async function failuresOf(deps: Deps, r: RunInfo, pr?: number): Promise<Failure[]> {
  const failed = (await deps.gh.jobsOf(r.id)).filter((j) => FAILED.has(j.conclusion));
  const out: Failure[] = [];
  for (const j of failed) {
    const f = await readJob(deps, r, j, pr);
    const aggregate =
      deps.otherRepo !== true &&
      r.path === AGGREGATE.workflow &&
      j.name === AGGREGATE.job &&
      failed.length > 1 &&
      f.readable &&
      f.class === 'code' &&
      !f.evidence;
    if (!aggregate) out.push(f);
  }
  return out;
}

/** A job for the terminal: every field GitHub or a log supplied goes through printable(). */
const show = (f: Failure): string => {
  const head = `${printable(f.name)} (${printable(f.workflow)}) · ${f.class}${f.class === 'code' && f.readable ? '' : ` (${printable(f.why)})`} · repro: ${f.repro || '-'}`;
  const stage = f.stage === '' ? [] : [f.stage];
  const lines = [...stage, ...f.cause].map((l) => `  ${printable(l)}`);
  return `${[head, ...lines, `  log: ${printable(f.log) || '-'}`].join('\n')}\n`;
};

const tally = (all: readonly Failure[]): string => {
  const n = (c: JobClass) => all.filter((f) => f.class === c).length;
  return `${all.length} failed job(s): ${n('code')} code, ${n('setup')} setup, ${n('infra')} infra`;
};

/** What stops an automatic re-run: a code or setup failure, or a log nobody could read. */
const blocks = (f: Failure): boolean => f.class !== 'infra' || !f.readable;

export interface Target {
  readonly pr?: number;
  readonly run?: string;
}

export async function ciFailures(
  deps: Deps,
  target: Target,
  options: { json: boolean; rerunInfra: boolean },
): Promise<number> {
  const say = options.json ? deps.note : deps.write;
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
  const gather = async (): Promise<Failure[]> => {
    const all: Failure[] = [];
    for (const r of runs) all.push(...(await failuresOf(deps, r, pr)));
    return all;
  };
  let failures = await gather();
  const blocking = (all: readonly Failure[]): string =>
    all
      .filter(blocks)
      .map((f) => `${printable(f.name)} is ${f.readable ? f.class : 'unreadable'}`)
      .join(', ');
  let refused = '';
  if (options.rerunInfra && failures.length > 0) {
    if (failures.some(blocks)) refused = blocking(failures);
    else {
      // GitHub refuses a re-run while its run is going, and a run still going can fail for real:
      // wait for every run of the head to end (gh's own watch), then read every job again.
      const going = runs.filter((r) => r.status !== 'completed');
      for (const r of going) {
        say(`bin/ci-failures: waiting for run ${r.id} (${printable(r.workflow)}) to end\n`);
        const dir = join(deps.dir, `${r.id}-${r.attempt}`);
        mkdirSync(dir, { recursive: true });
        await deps.gh.watchRun(r.id, join(dir, `watch.${process.pid}-${randomUUID()}.log`));
      }
      if (going.length > 0) {
        failures = await gather();
        if (failures.some(blocks)) refused = `after the runs ended: ${blocking(failures)}`;
      }
    }
  }
  // One report, of the final state: what the re-run decision below was made on.
  if (options.json) deps.write(`${JSON.stringify(failures, null, 2)}\n`);
  else for (const f of failures) deps.write(show(f));
  const summary = `bin/ci-failures: ${where}: ${tally(failures)}`;
  const code = failures.length === 0 ? EXIT.ok : failures.some(blocks) ? EXIT.red : EXIT.infra;
  if (!options.rerunInfra || failures.length === 0) {
    say(`${summary}\n`);
    return code;
  }
  if (refused !== '') {
    say(`${summary}; --rerun-infra refused: ${refused}\n`);
    return EXIT.red;
  }
  for (const r of runs.filter((x) => failures.some((f) => f.run === x.id))) {
    await deps.gh.rerunFailed(r.id);
    say(`bin/ci-failures: re-running the failed jobs of run ${r.id} (${printable(r.workflow)})\n`);
  }
  say(`${summary}; re-run started\n`);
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
        note: (t) => process.stderr.write(t),
        otherRepo: repo !== undefined,
      },
      {
        ...(pr === undefined ? {} : { pr }),
        ...(runId === undefined ? {} : { run: runId }),
      },
      { json: flagBool(args, 'json'), rerunInfra: flagBool(args, 'rerun-infra') },
    );
  });
}
