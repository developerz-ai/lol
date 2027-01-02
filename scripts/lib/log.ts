// Steps of a script: each one's output goes to tmp/lol/<script>/NN-<step>.log, the terminal gets
// one line per step (on a TTY, where a running step shows how far it is; the whole output with
// LOL_VERBOSE=1 or in CI), a failure prints a
// digest of what broke, and the script ends with one summary line. In GitHub Actions each step
// is a folded group and a row of the job summary.

import {
  appendFileSync,
  existsSync,
  lstatSync,
  mkdirSync,
  readdirSync,
  renameSync,
  rmSync,
  symlinkSync,
} from 'node:fs';
import { cpus } from 'node:os';
import { join, relative } from 'node:path';
import { bareBox, bareBoxLacks } from './bare-box';
import type { Runner, RunOptions, RunResult } from './exec';
import { EXIT, ScriptExit, shutdown } from './exit';
import { fixedAddresses } from './fixed-addresses';
import { heavyWrap } from './heavy';
import type { Lock } from './lock';
import { Progress } from './progress';

const MAX_FILES = 200;
const MAX_HITS = 60;
const TAIL = 15;

const DIAGNOSTIC =
  /: (fatal |internal compiler )?error:|: error TS\d+:|: warning:|FAILED:|\*\*\*(Failed|Timeout|Exception|Not Run)|undefined reference|Sanitizer|runtime error:|CMake Error|^ninja: error:/;
/** An entry of ctest's closing list; a ctest newer than 3.28 appends the case's labels. */
const CTEST_FAILED =
  /^\s+\d+ - .* \((Failed|Timeout|SEGFAULT|Subprocess aborted|Not Run)\)( [^()]*)?$/;
const SCRIPT_REFUSAL = /^[a-z/_.-]+: .*(is red|refused|missing|no [a-z_/.]+ at )/;
// biome-ignore lint/suspicious/noControlCharactersInRegex: ANSI colour codes are what it strips
const ANSI = /\x1b\[[0-9;]*m/g;

/**
 * What broke, from a build or test log, line by line in one pass: every file that failed to build
 * (ninja's `FAILED:` lines; builds keep going, so there can be many), then each diagnostic once.
 * Memory is bounded by the caps, not the log. Without either, the log's last lines.
 */
export class Digest {
  private readonly files: string[] = [];
  private readonly seenFiles = new Set<string>();
  private readonly hits: string[] = [];
  private readonly seenHits = new Set<string>();
  private readonly tail: string[] = [];

  push(raw: string): void {
    const line = raw.replace(ANSI, '');
    this.tail.push(line);
    if (this.tail.length > TAIL) this.tail.shift();
    if (line.startsWith('FAILED: ')) {
      const file = line.slice('FAILED: '.length).trimEnd();
      if (this.files.length < MAX_FILES && !this.seenFiles.has(file)) {
        this.seenFiles.add(file);
        this.files.push(file);
      }
      return;
    }
    if (DIAGNOSTIC.test(line) || CTEST_FAILED.test(line) || SCRIPT_REFUSAL.test(line)) {
      const hit = line.trimStart();
      if (this.hits.length < MAX_HITS && !this.seenHits.has(hit)) {
        this.seenHits.add(hit);
        this.hits.push(hit);
      }
    }
  }

  lines(): string[] {
    const out: string[] = [];
    if (this.files.length > 0) {
      out.push(`failed to build (${this.files.length}):`, ...this.files.map((f) => `  ${f}`));
    }
    if (this.hits.length > 0) {
      if (this.files.length > 0) out.push('diagnostics:');
      out.push(...this.hits);
    } else if (this.files.length === 0) {
      out.push(...this.tail.filter((l, i) => l !== '' || i < this.tail.length - 1));
    }
    return out;
  }
}

/** Each line of a file, streamed: a huge log is never held whole. */
export async function eachLine(path: string, fn: (line: string) => void): Promise<void> {
  const decoder = new TextDecoder();
  let rest = '';
  for await (const chunk of Bun.file(path).stream()) {
    const lines = (rest + decoder.decode(chunk, { stream: true })).split('\n');
    rest = lines.pop() ?? '';
    for (const line of lines) fn(line);
  }
  rest += decoder.decode();
  if (rest !== '') fn(rest);
}

/** The digest of a log file, streamed line by line. */
export async function digestFile(path: string): Promise<string[]> {
  const digest = new Digest();
  await eachLine(path, (line) => digest.push(line));
  return digest.lines();
}

/** A ctest log's totals line and its failed tests, read line by line. */
export async function ctestResult(path: string): Promise<{ passed: string; failed: string[] }> {
  let passed = '';
  let inFailed = false;
  const failed: string[] = [];
  await eachLine(path, (line) => {
    const total = /\d+% tests passed.*/.exec(line);
    if (total !== null) passed = total[0];
    if (line.startsWith('The following tests FAILED:')) inFailed = true;
    else if (inFailed && /^\s+\d+ - /.test(line)) failed.push(line.trim());
    else if (inFailed && line.trim() !== '') inFailed = false;
  });
  return { passed, failed };
}

/** Run logs older than this are pruned when a new run of the same script starts. */
const KEEP_RUNS_MS = 24 * 3600 * 1000;

/** A run's own directory: <UTC stamp>-<pid>-<hex>, so nobody else's name looks like one. */
const RUN_DIR = /^\d{8}T\d{6}-\d+-[0-9a-f]{4}$/;

/** A new one's name. */
export function runName(now = Date.now()): string {
  const stamp = new Date(now).toISOString().replace(/[-:]/g, '').replace(/\..*/, '');
  return `${stamp}-${process.pid}-${crypto.randomUUID().slice(0, 4)}`;
}

/** When something in `path` was last written, links not followed; what cannot be
 * read, or goes meanwhile (another run prunes too), is new. */
function lastWrite(path: string): number {
  const stat = lstatSync(path, { throwIfNoEntry: false });
  if (stat === undefined) return Number.POSITIVE_INFINITY;
  if (!stat.isDirectory()) return stat.mtimeMs;
  try {
    const inside = readdirSync(path).map((name) => lastWrite(join(path, name)));
    return Math.max(stat.mtimeMs, ...inside);
  } catch {
    return Number.POSITIVE_INFINITY;
  }
}

/**
 * The run dirs under `base` in which nothing was written for a day, with their age: a run that is
 * still going writes its logs, though its directory looks as old as its last new file. Nothing
 * with another name, and nothing through a link.
 */
export function oldRuns(base: string): Map<string, number> {
  const now = Date.now();
  const old = new Map<string, number>();
  if (lstatSync(base, { throwIfNoEntry: false })?.isDirectory() !== true) return old;
  for (const entry of readdirSync(base, { withFileTypes: true })) {
    if (!entry.isDirectory() || !RUN_DIR.test(entry.name)) continue;
    const path = join(base, entry.name);
    const age = now - lastWrite(path);
    if (age > KEEP_RUNS_MS) old.set(path, age);
  }
  return old;
}

/** Deletes them. */
export function pruneRuns(base: string): void {
  for (const path of oldRuns(base).keys()) rmSync(path, { recursive: true, force: true });
}

/** ccache's counters, from `ccache --print-stats`. */
export function parseCcacheStats(text: string): { hits: number; misses: number } {
  let hits = 0;
  let misses = 0;
  for (const line of text.split('\n')) {
    const [key, value] = line.split('\t');
    const n = Number(value);
    if (key === 'direct_cache_hit' || key === 'preprocessed_cache_hit') hits += n;
    if (key === 'cache_miss') misses += n;
  }
  return { hits, misses };
}

export interface StepsOptions {
  /** bin/<name>: names the log dir and prefixes every message. */
  readonly script: string;
  /** The repo root; logs go under <root>/tmp/lol/<name>/<run>/, with <name>/last pointing at it. */
  readonly root: string;
  readonly run: Runner;
  readonly env?: Readonly<Record<string, string | undefined>>;
  /** Where messages go (stderr by default). */
  readonly write?: (text: string) => void;
  /** The width of the terminal they go to, 0 for none (stderr's by default). */
  readonly columns?: number;
  /** Ctrl-C (exit.ts's shutdown by default): a step it cut is not red, just over. */
  readonly signal?: AbortSignal;
}

export interface StepOptions extends Pick<RunOptions, 'cwd' | 'env' | 'timeoutMs' | 'input'> {
  /** Queue the command through `heavy` (builds, test suites). */
  readonly heavy?: boolean;
  /**
   * The longest the command itself may run, its whole process group killed past it (coreutils
   * `timeout`, inside the heavy queue: the wait for a slot does not count). A stalled download
   * must not hold a slot for ever.
   */
  readonly limitMs?: number;
  /** Run it as in a small container (bare-box.ts); what of that cannot be made here is noted. */
  readonly bareBox?: boolean;
  /** Run it, and all it starts, at fixed addresses (fixed-addresses.ts). */
  readonly fixedAddresses?: boolean;
}

/** `argv` in the conditions its step asks for. */
export function inConditions(argv: readonly string[], options: StepOptions): readonly string[] {
  const boxed = options.bareBox === true ? bareBox(argv) : argv;
  return options.fixedAddresses === true ? fixedAddresses(boxed) : boxed;
}

/** The processor time of the whole machine so far, all of it and what was not idle. */
export function machineCpu(cores = cpus()): { busy: number; total: number } {
  let busy = 0;
  let total = 0;
  for (const { times } of cores) {
    const all = times.user + times.nice + times.sys + times.idle + times.irq;
    total += all;
    busy += all - times.idle;
  }
  return { busy, total };
}

/**
 * How busy the machine was in between, for a step's time: a CI runner has one job, so it was the
 * step. Below some 80% it mostly waited, and could run more processes than there are cores.
 */
export function cpuShare(
  before: ReturnType<typeof machineCpu>,
  after: ReturnType<typeof machineCpu>,
): string {
  const total = after.total - before.total;
  return total <= 0 ? '' : ` at ${Math.round((100 * (after.busy - before.busy)) / total)}% cpu`;
}

/** coreutils timeout's exit when the limit hit. */
const TIMED_OUT = 124;

/** `argv`, ended after `ms`: SIGTERM, and SIGKILL 30 s later. macOS has no timeout(1). */
export function timeLimited(
  argv: readonly string[],
  ms: number,
  platform: string = process.platform,
): string[] {
  const timeout =
    platform === 'darwin'
      ? join(import.meta.dir, '../../tests/support/macos-bin/timeout')
      : 'timeout';
  return [timeout, '-k', '30s', `${Math.ceil(ms / 1000)}s`, ...argv];
}

export class Steps {
  readonly logs: string;
  /** What this run holds (Holds): its build dirs, its TMPDIR. Every step holds them too, so one
   * that outlives a killed run keeps its directories from the next run until it ends. */
  readonly locks: Lock[] = [];
  private readonly name: string;
  private readonly env: Readonly<Record<string, string | undefined>>;
  private readonly write: (text: string) => void;
  private readonly columns: number;
  private readonly started = performance.now();
  private readonly times: string[] = [];
  /** The job summary's table has its header (GitHub Actions). */
  private summaryTable = false;
  private n = 0;
  private readonly logPaths = new Map<string, string>();
  private ccacheStart: { hits: number; misses: number } | undefined;

  constructor(private readonly options: StepsOptions) {
    this.name = options.script.replace(/^bin\//, '');
    this.env = options.env ?? process.env;
    this.write = options.write ?? ((text) => process.stderr.write(text));
    const { isTTY, columns } = process.stderr;
    this.columns = options.columns ?? (isTTY && options.write === undefined ? columns || 80 : 0);
    // LOL_LOGS: a caller that deletes this checkout afterwards (bin/integrate) keeps the logs.
    const given = this.env['LOL_LOGS'];
    if (given !== undefined && given !== '') {
      this.logs = given;
      mkdirSync(this.logs, { recursive: true });
      return;
    }
    // One directory per run: two runs in one checkout never truncate each other's logs.
    const base = join(options.root, 'tmp', 'lol', this.name);
    mkdirSync(base, { recursive: true });
    pruneRuns(base);
    this.logs = join(base, runName());
    mkdirSync(this.logs, { recursive: true });
    // <name>/last: the newest run, swapped in atomically.
    const link = join(base, `last.${process.pid}`);
    rmSync(link, { force: true });
    symlinkSync(relative(base, this.logs), link);
    renameSync(link, join(base, 'last'));
  }

  private get ci(): boolean {
    return this.env['GITHUB_ACTIONS'] !== undefined;
  }

  private get verbose(): boolean {
    return this.ci || (this.env['LOL_VERBOSE'] ?? '') !== '';
  }

  /** Starts counting ccache hits for the summary line. */
  async markCcache(): Promise<void> {
    const stats = await this.options.run(['ccache', '--print-stats']);
    if (stats.code === 0) this.ccacheStart = parseCcacheStats(stats.stdout);
  }

  /** Runs one step; on failure prints the digest and throws exit 1 (or 75 passed through). */
  async step(name: string, argv: readonly string[], options: StepOptions = {}): Promise<RunResult> {
    this.n += 1;
    const log = join(
      this.logs,
      `${String(this.n).padStart(2, '0')}-${name.replaceAll(' ', '-')}.log`,
    );
    this.logPaths.set(name, log);
    if (this.ci) this.write(`::group::${this.options.script}: ${name}\n`);
    const limit = options.limitMs;
    const placed = inConditions(argv, options);
    const lacks = options.bareBox === true ? bareBoxLacks() : undefined;
    if (lacks !== undefined && !this.times.includes(lacks)) this.note(lacks);
    const bounded = limit === undefined ? placed : timeLimited(placed, limit);
    const command = options.heavy === true ? heavyWrap(bounded, this.env) : bounded;
    const before = machineCpu();
    const result = await this.watched(name, log, command, {
      ...(options.cwd === undefined ? {} : { cwd: options.cwd }),
      ...(options.env === undefined ? {} : { env: options.env }),
      ...(options.input === undefined ? {} : { input: options.input }),
      ...(options.timeoutMs === undefined ? {} : { timeoutMs: options.timeoutMs }),
      fds: this.locks.map((l) => l.fd),
    });
    if (this.ci) this.write('::endgroup::\n');
    const secs = Math.round(result.ms / 1000);
    const took = `${secs}s${this.ci ? cpuShare(before, machineCpu()) : ''}`;
    this.times.push(`${name} ${took}`);
    this.summaryRow(name, result.code, took);
    const where = relative(this.options.root, log);
    if (result.code !== 0 && (this.options.signal ?? shutdown.signal).aborted) {
      // Cut by Ctrl-C: main prints "interrupted" and exits 130; a digest or "is red" would lie.
      throw new ScriptExit(130, '');
    }
    if (result.code !== 0) {
      // A command that never started (127) has no log: its stderr says why.
      const digest = existsSync(log) ? await digestFile(log) : result.stderr.trim().split('\n');
      for (const line of digest) this.write(`  ${line}\n`);
      if (result.code === EXIT.refused) {
        throw new ScriptExit(
          EXIT.refused,
          `${this.options.script}: ${name} refused to grade (a precondition is missing) after ${secs}s · log ${where}`,
        );
      }
      const hitLimit = limit !== undefined && result.code === TIMED_OUT;
      const why = result.timedOut || hitLimit ? 'timed out' : 'is red';
      const cap = hitLimit ? ` (limit ${Math.round(limit / 60_000)} min)` : '';
      throw new ScriptExit(
        EXIT.red,
        `${this.options.script}: ${name} ${why} after ${secs}s${cap} · log ${where}`,
      );
    }
    if (!this.verbose && this.columns > 0) this.write(`  ${name} ${secs}s\n`);
    return result;
  }

  /** Runs a step's command: all it says goes to `log`, and here too, whole or as its progress. */
  private async watched(
    name: string,
    log: string,
    argv: readonly string[],
    options: RunOptions,
  ): Promise<RunResult> {
    if (this.verbose) {
      const onOutput = (chunk: Uint8Array): void => void process.stderr.write(chunk);
      return this.options.run(argv, { ...options, logFile: log, onOutput });
    }
    using progress = new Progress(name, relative(this.options.root, log), {
      columns: this.columns,
      write: this.write,
    });
    const onOutput = (chunk: Uint8Array): void => progress.push(chunk);
    // Awaited here: the progress line goes when the command is over, not before.
    return await this.options.run(argv, { ...options, logFile: log, onOutput });
  }

  /** The log file of the step named `name` in this run. */
  logFor(name: string): string | undefined {
    return this.logPaths.get(name);
  }

  /** A line of output now, beside the step lines (stderr by default). */
  say(text: string): void {
    this.write(`  ${text}\n`);
  }

  /** A line in the summary for something decided without a command. */
  note(text: string): void {
    this.times.push(text);
  }

  /** The one-line summary: verdict, total time, each step's time, ccache, logs. */
  async summary(verdict: string, extra?: string): Promise<string> {
    const parts = [
      `${this.options.script}: ${verdict} in ${Math.round((performance.now() - this.started) / 1000)}s (${this.times.join(', ')})`,
    ];
    if (extra !== undefined && extra !== '') parts.push(extra);
    if (this.ccacheStart !== undefined) {
      const stats = await this.options.run(['ccache', '--print-stats']);
      const now = parseCcacheStats(stats.stdout);
      const hits = now.hits - this.ccacheStart.hits;
      const total = hits + now.misses - this.ccacheStart.misses;
      parts.push(
        total > 0
          ? `ccache ${hits}/${total} hit (${Math.round((100 * hits) / total)}%)`
          : 'ccache: nothing compiled',
      );
    }
    parts.push(`logs ${relative(this.options.root, this.logs)}/`);
    const line = parts.join(' · ');
    this.write(`${line}\n`);
    return line;
  }

  private summaryRow(name: string, code: number, took: string): void {
    const file = this.env['GITHUB_STEP_SUMMARY'];
    if (file === undefined || file === '') return;
    if (!this.summaryTable) {
      this.summaryTable = true;
      const head = '| stage | result | time |\n| --- | --- | --- |\n';
      appendFileSync(file, `### ${this.options.script}\n\n${head}`);
    }
    appendFileSync(file, `| ${name} | ${code === 0 ? 'ok' : `exit ${code}`} | ${took} |\n`);
  }
}
