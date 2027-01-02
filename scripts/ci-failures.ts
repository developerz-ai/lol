// bin/ci-failures [<pr>|--run <id>]: why CI is red, per failed job: its conclusion, the steps that
// did not succeed, its bin/check stage, the cause lines from its log, and the bin/ci leg that
// reproduces it locally. It reports; whether to re-run is the reader's call.

import { mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { CI_SCRIPT_JOBS, WORKFLOW } from './ci';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs } from './lib/args';
import { Causes, cleanLine, saysNothing } from './lib/ci-log';
import { macosJob } from './lib/ci-scope';
import { run } from './lib/exec';
import { EXIT, main, ScriptExit, usage } from './lib/exit';
import { Gh, type JobInfo, needGh, type RunInfo } from './lib/gh';
import { eachLine } from './lib/log';
import { printable } from './lib/terminal';
import { type MacosLeg, parseLegs, parseMacosLegs, parseWebLegs } from './lib/workflow';

export const HELP = `Usage: bin/ci-failures [<pr> | --run <id>] [--json] [--save <dir>] [--repo <owner/name>]

Every failed, cancelled or timed-out job of the newest run of each workflow on the PR's head (no
argument: the checked-out branch's PR), or of one run; the jobs of the attempt it read, never a
later one. Not the jobs that ci's \`stop\` cancelled because lint was red. For each:
  <job> (<workflow>) · <conclusion> · repro: bin/ci <leg>, or what replays a fuzz target's input
    step <name>: <conclusion>   each step that neither succeeded nor was skipped
    bin/check: <stage> is red after …
    the cause, deduped, at most 40 lines: compiler and clang-tidy errors (file:line: message),
    Catch2 FAILED blocks (assertion and expansion), ctest's failed list, sanitizer reports (the
    report line, three frames, SUMMARY), bin/setup missing: lines, GitHub's error annotations;
    else what the stage itself printed as its errors; else the failed step's last 15 lines
    rerun: gh run rerun <run> --job <job>
It says what failed, never whether a re-run would pass: that is your call. Logs are read per
invocation, streamed and dropped (only the lines above are kept); nothing is cached.
  --run <id>      one run (its current attempt) instead of the PR's
  --json          stdout is only [{run, attempt, workflow, job, name, conclusion, steps, stage,
                  cause, tail, repro, log}]; the summary goes to stderr
  --save <dir>    also write each job's log there, cleaned (no colour, controls or timestamps), as
                  <run>-<attempt>-<job>.log; <dir> must not exist (it is created here)
  --repo <o/n>    the repo (default: lol's own; the bin/ wrapper runs from lol's root); with it,
                  give <pr> or --run: the checked-out branch is lol's

Exit codes: 0 no failed job · 1 a job failed (or a gh call failed) · 64 bad usage · 75 gh or bun
is missing`;

const FAILED = new Set(['failure', 'cancelled', 'timed_out', 'startup_failure']);

export interface Failure {
  readonly run: string;
  readonly attempt: number;
  readonly workflow: string;
  readonly job: string;
  readonly name: string;
  readonly conclusion: string;
  readonly steps: JobInfo['steps'];
  readonly stage: string;
  readonly cause: readonly string[];
  /** The failed step's last lines (else the log's): shown when no cause was recognised. */
  readonly tail: readonly string[];
  readonly repro: string;
  /** Where --save wrote the log, '' without it. */
  readonly log: string;
}

/** The local command that runs what a CI job runs, from bin/ci's legs; '' when there is none. */
export function reproFor(
  job: string,
  legs: readonly string[],
  pr: number | undefined,
  macos: readonly MacosLeg[] = [],
): string {
  const machine = macos.find((m) => macosJob(m) === job);
  if (machine !== undefined && machine.args !== '') return `bin/test ${machine.args}`;
  const leg = /^bin\/check \((.+)\)$/.exec(job)?.[1];
  if (leg !== undefined && legs.includes(leg)) return `bin/ci ${leg}`;
  const whole = job.replace(/ \(\d+\)$/, ''); // one of several machines, of fuzz and macos
  if (CI_SCRIPT_JOBS[whole] === undefined) return '';
  return job === 'revert-guard' && pr !== undefined ? `bin/ci ${job} ${pr}` : `bin/ci ${whole}`;
}

/** What a fuzz job crashed on is an artifact of its run, and ci/fuzz.sh fetches it. */
const replayOf = (run: string, cause: readonly string[]): string | undefined =>
  cause.some((l) => /^fuzz: \S+ crashed: build\//.test(l))
    ? `ci/fuzz.sh --replay ${run}`
    : undefined;

export interface Deps {
  readonly gh: Gh;
  readonly legs: readonly string[];
  readonly macos?: readonly MacosLeg[];
  /** The repo is another than lol (--repo): its jobs have no bin/ci leg. */
  readonly otherRepo?: boolean;
  /** --save: a directory this invocation created, the logs written there. */
  readonly save?: string;
  /** stdout: the report (pure JSON with --json). */
  readonly write: (text: string) => void;
  /** stderr: the summary with --json. */
  readonly note: (text: string) => void;
}

/**
 * One job's log, fetched now into a private temporary file that is removed before this returns,
 * streamed through the extractors: only their bounded lines stay in memory.
 */
async function readJob(deps: Deps, r: RunInfo, j: JobInfo, pr?: number): Promise<Failure> {
  const causes = new Causes();
  const scratch = mkdtempSync(join(tmpdir(), 'lol-ci-failures-'));
  const saved = deps.save === undefined ? '' : join(deps.save, `${r.id}-${r.attempt}-${j.id}.log`);
  let unavailable = '';
  try {
    const raw = join(scratch, 'job.log');
    try {
      await deps.gh.jobLog(j.id, raw);
    } catch (error) {
      // An expired or failed log read hides this job's cause, not the other jobs'.
      if (!(error instanceof ScriptExit) || error.code !== EXIT.red) throw error;
      unavailable = `log unavailable: ${error.message}`;
    }
    if (unavailable === '') {
      const out = saved === '' ? undefined : Bun.file(saved).writer();
      await eachLine(raw, (line) => {
        out?.write(`${cleanLine(line)}\n`);
        causes.push(line);
      });
      await out?.end();
    }
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
  return {
    run: r.id,
    attempt: r.attempt,
    workflow: r.workflow,
    job: j.id,
    name: j.name,
    conclusion: j.conclusion,
    steps: j.steps,
    stage: causes.stage,
    cause: unavailable === '' ? causes.lines() : [unavailable],
    tail: causes.tail(),
    repro:
      deps.otherRepo === true
        ? ''
        : (replayOf(r.id, causes.lines()) ?? reproFor(j.name, deps.legs, pr, deps.macos)),
    log: unavailable === '' ? saved : '',
  };
}

/** A job for the terminal: every field GitHub or a log supplied goes through printable(). */
const show = (f: Failure): string => {
  const head = `${printable(f.name)} (${printable(f.workflow)}) · ${printable(f.conclusion)} · repro: ${f.repro || '-'}`;
  const lines = [
    ...f.steps.map((s) => `step ${s.name}: ${s.conclusion}`),
    ...(f.stage === '' ? [] : [f.stage]),
    ...f.cause,
    ...(f.cause.every(saysNothing)
      ? [
          `(no cause recognised; the ${f.cause.length > 0 ? 'failed step' : 'log'} ends:)`,
          ...f.tail,
        ]
      : []),
    `rerun: gh run rerun ${f.run} --job ${f.job}`,
    ...(f.log === '' ? [] : [`log: ${f.log}`]),
  ].map((l) => `  ${printable(l)}`);
  return `${[head, ...lines].join('\n')}\n`;
};

export interface Target {
  readonly pr?: number;
  readonly run?: string;
}

export async function ciFailures(
  deps: Deps,
  target: Target,
  options: { json: boolean },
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
  for (const r of runs) {
    // The attempt read above, pinned: a re-run started since is another attempt's jobs.
    const jobs = await deps.gh.jobsOf(r.id, r.attempt);
    // Red lint ends the run (ci.yml's `stop`): what was cancelled with it has nothing to say. Where
    // `stop` was skipped, someone else cancelled. It may have ended itself with the rest.
    const stopped = jobs.some(
      (j) => j.name === 'stop' && ['success', 'cancelled'].includes(j.conclusion),
    );
    for (const j of jobs)
      if (FAILED.has(j.conclusion) && !(stopped && j.conclusion === 'cancelled'))
        failures.push(await readJob(deps, r, j, pr));
  }
  if (options.json) deps.write(`${JSON.stringify(failures, null, 2)}\n`);
  else for (const f of failures) deps.write(show(f));
  const going = runs.filter((r) => r.status !== 'completed').length;
  (options.json ? deps.note : deps.write)(
    `bin/ci-failures: ${where}: ${failures.length} failed job(s)${going > 0 ? `, ${going} run(s) still going` : ''}${deps.save === undefined ? '' : `; logs in ${deps.save}`}\n`,
  );
  return failures.length === 0 ? EXIT.ok : EXIT.red;
}

/** --save's directory: created here, never an existing one (two runs never mix their logs). */
export function claimSave(dir: string): string {
  try {
    mkdirSync(dir);
  } catch (error) {
    const code = (error as NodeJS.ErrnoException).code;
    if (code === 'EEXIST') throw usage(`bin/ci-failures: --save ${dir} exists: give a new path`);
    throw usage(`bin/ci-failures: cannot create --save ${dir}: ${code ?? String(error)}`);
  }
  return dir;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['json']);
    onlyFlags(args, ['run', 'json', 'save', 'repo']);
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
    needGh('bin/ci-failures');
    const root = join(import.meta.dir, '..');
    const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
    const legs = [...parseLegs(workflow), ...parseWebLegs(workflow)].map((l) => l.name);
    const save = flagString(args, 'save');
    return ciFailures(
      {
        gh: new Gh(run, root, undefined, repo),
        legs,
        macos: parseMacosLegs(workflow),
        write: (t) => process.stdout.write(t),
        note: (t) => process.stderr.write(t),
        otherRepo: repo !== undefined,
        ...(save === undefined ? {} : { save: claimSave(save) }),
      },
      {
        ...(pr === undefined ? {} : { pr }),
        ...(runId === undefined ? {} : { run: runId }),
      },
      { json: flagBool(args, 'json') },
    );
  });
}
