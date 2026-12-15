// Steps of a script: each one's output goes to tmp/lol/<script>/NN-<step>.log, the terminal gets
// one line per step (on a TTY; the whole output with LOL_VERBOSE=1 or in CI), a failure prints a
// digest of what broke, and the script ends with one summary line. In GitHub Actions each step
// is a folded group and a row of the job summary.

import { appendFileSync, mkdirSync, readdirSync, rmSync } from 'node:fs';
import { join, relative } from 'node:path';
import type { Runner, RunOptions, RunResult } from './exec';
import { EXIT, ScriptExit } from './exit';
import { heavyWrap } from './heavy';

const MAX_FILES = 200;
const MAX_HITS = 60;
const TAIL = 15;

const DIAGNOSTIC =
  /: (fatal )?error:|: warning:|FAILED:|\*\*\*(Failed|Timeout|Exception)|undefined reference|Sanitizer|runtime error:|CMake Error|^ninja: error:/;
const CTEST_FAILED = /^\s+\d+ - .* \((Failed|Timeout|SEGFAULT|Subprocess aborted)\)$/;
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

/** The digest of a log file, streamed line by line. */
export async function digestFile(path: string): Promise<string[]> {
  const digest = new Digest();
  const decoder = new TextDecoder();
  let rest = '';
  for await (const chunk of Bun.file(path).stream()) {
    const text = rest + decoder.decode(chunk, { stream: true });
    const lines = text.split('\n');
    rest = lines.pop() ?? '';
    for (const line of lines) digest.push(line);
  }
  rest += decoder.decode();
  if (rest !== '') digest.push(rest);
  return digest.lines();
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
  /** The repo root; logs go under <root>/tmp/lol/<name>/. */
  readonly root: string;
  readonly run: Runner;
  readonly env?: Readonly<Record<string, string | undefined>>;
  /** Where messages go (stderr by default). */
  readonly write?: (text: string) => void;
}

export interface StepOptions extends Pick<RunOptions, 'cwd' | 'env' | 'timeoutMs'> {
  /** Queue the command through `heavy` (builds, test suites). */
  readonly heavy?: boolean;
}

export class Steps {
  readonly logs: string;
  private readonly name: string;
  private readonly env: Readonly<Record<string, string | undefined>>;
  private readonly write: (text: string) => void;
  private readonly started = performance.now();
  private readonly times: string[] = [];
  private n = 0;
  private readonly logPaths = new Map<string, string>();
  private ccacheStart: { hits: number; misses: number } | undefined;

  constructor(private readonly options: StepsOptions) {
    this.name = options.script.replace(/^bin\//, '');
    this.env = options.env ?? process.env;
    // LOL_LOGS: a caller that deletes this checkout afterwards (bin/integrate) keeps the logs.
    this.logs = this.env['LOL_LOGS'] ?? join(options.root, 'tmp', 'lol', this.name);
    this.write = options.write ?? ((text) => process.stderr.write(text));
    mkdirSync(this.logs, { recursive: true });
    for (const file of readdirSync(this.logs)) {
      if (file.endsWith('.log')) rmSync(join(this.logs, file), { force: true });
    }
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
    const command = options.heavy === true ? heavyWrap(argv, this.env) : argv;
    const result = await this.options.run(command, {
      ...(options.cwd === undefined ? {} : { cwd: options.cwd }),
      ...(options.env === undefined ? {} : { env: options.env }),
      ...(options.timeoutMs === undefined ? {} : { timeoutMs: options.timeoutMs }),
      logFile: log,
      tee: this.verbose,
    });
    if (this.ci) this.write('::endgroup::\n');
    const secs = Math.round(result.ms / 1000);
    this.times.push(`${name} ${secs}s`);
    this.summaryRow(name, result.code, secs);
    const where = relative(this.options.root, log);
    if (result.code !== 0) {
      for (const line of await digestFile(log)) this.write(`  ${line}\n`);
      if (result.code === EXIT.refused) {
        throw new ScriptExit(
          EXIT.refused,
          `${this.options.script}: ${name} refused to grade (a precondition is missing) after ${secs}s · log ${where}`,
        );
      }
      const why = result.timedOut ? 'timed out' : 'is red';
      throw new ScriptExit(
        EXIT.red,
        `${this.options.script}: ${name} ${why} after ${secs}s · log ${where}`,
      );
    }
    if (!this.verbose && process.stderr.isTTY) this.write(`  ${name} ${secs}s\n`);
    return result;
  }

  /** The log file of the step named `name` in this run. */
  logFor(name: string): string | undefined {
    return this.logPaths.get(name);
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

  private summaryRow(name: string, code: number, secs: number): void {
    const file = this.env['GITHUB_STEP_SUMMARY'];
    if (file === undefined || file === '') return;
    appendFileSync(file, `| ${name} | ${code === 0 ? 'ok' : `exit ${code}`} | ${secs}s |\n`);
  }
}
