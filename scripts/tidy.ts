// bin/tidy: clang-tidy over lol's own sources, one process per file in parallel, with a cache of
// clean results (lib/tidy-cache.ts) and a filter for two analyzer false positives in third-party
// headers. bin/check picks the files; this grades them.

import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  realpathSync,
  rmSync,
  statSync,
  writeFileSync,
} from 'node:fs';
import { availableParallelism, tmpdir } from 'node:os';
import { dirname, join, relative, resolve } from 'node:path';
import { flagBool, flagString, onlyFlags, parseArgs } from './lib/args';
import { buildName, build as buildTargets, configure, useSeat } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { EXIT, main, refuse, ScriptExit, shutdown, usage } from './lib/exit';
import { Git } from './lib/git';
import { inSlot, type SlotOptions, takeSlot } from './lib/heavy';
import { Holds } from './lib/holds';
import { llvmTool } from './lib/llvm';
import { holderOf, tryLock } from './lib/lock';
import { Steps } from './lib/log';
import {
  type CompileEntry,
  cacheDir,
  distinctCommands,
  drifted,
  Files,
  type Fingerprint,
  fingerprint,
  forClang,
  KEEP_MS,
  type KeyInputs,
  rerooted,
  splitHeaders,
  TICK_MS,
  TidyCache,
  tidyEnv,
  toolFiles,
  Uncacheable,
  unrooted,
} from './lib/tidy-cache';
import { configureLine, jobs, needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/tidy [--preset <name>] (--all | file...) | bin/tidy --self-test | bin/tidy -h

clang-tidy (.clang-tidy: bugprone, clang-analyzer, concurrency, cppcoreguidelines, performance,
...) over lol's own sources, one clang-tidy per file in parallel, with a configured preset's
compile database.
  file...        exactly these files (bin/check passes the change's scope: bin/check -h)
  --all          every src/, tests/ and bench/ .cpp
  --preset       compile database to use, a directory under build/ (default: debug, or
                 debug@<seat> with LOL_SEAT, configured here when it is missing or lacks a
                 named file); one that is named must be there
  --self-test    prove that the third-party filter keeps our own errors and that the cache sees a
                 removed NOLINT (also run before every check): a null dereference planted in a
                 src/ file must stay red

A file whose every input is the one that was clean before is not analysed again: its result comes
from ~/.cache/lol-tidy ($XDG_CACHE_HOME/lol-tidy), shared by every checkout. The key covers the
preprocessed file, the bytes of every header it reads, the .clang-tidy files, the compile command
and clang-tidy itself (scripts/lib/tidy-cache.ts lists each input and why). Only clean results are
kept, for 14 days after their last use; deleting the directory is always safe.

Several runs at once take turns: the first file that needs an analysis queues the run through
\`heavy\`, or on a box without it waits for the run before it, and says who that is. A run whose
files are all in the cache never waits, and one that waited looks there again. bin/check has its
turn already.

Env:   LOL_JOBS parallel clang-tidy processes (default: the cores)

Exit codes: 0 clean · 64 bad usage · 75 no clang-tidy of CI's major, or no compile database ·
other: findings`;

const SCRIPT = 'bin/tidy';
const say = (text: string): void => void process.stderr.write(`${SCRIPT}: ${text}\n`);

// ---- the filter -----------------------------------------------------------------------------

const FINDING = /^(\/[^:]+):[0-9]+:[0-9]+: (?:warning|error): /;
const TALLY =
  /^[0-9]+ (?:warnings?|errors?)(?: and [0-9]+ errors?)? generated|^Suppressed |^Use -header-filter/;

/**
 * Two verified analyzer false positives inside third-party headers are still reported when their
 * path passes through our code (such a note overrides HeaderFilterRegex), and the header can be
 * neither fixed nor NOLINTed from here, so exactly these are dropped with their notes:
 *   boost/asio/   core.CallAndMessage, core.NullDereference: the analyzer does not model C++20
 *                 coroutine promises, so every co_await sees an "uninitialized" frame pointer
 *   catch2/       optin.core.EnumCastOutOfRange: REQUIRE_FALSE ORs ResultDisposition flags
 * Any other finding, in any file, stays.
 */
export function filter(
  log: string,
  root: string,
): { log: string; errors: number; dropped: number } {
  const kept: string[] = [];
  let errors = 0;
  let dropped = 0;
  let drop = false;
  for (const line of log.split('\n')) {
    const path = FINDING.exec(line)?.[1];
    if (path !== undefined) {
      const ours = path.startsWith(`${root}/src/`) || path.startsWith(`${root}/tests/`);
      const asio =
        path.includes('/include/boost/asio/') &&
        /\[clang-analyzer-core\.(CallAndMessage|NullDereference)[\],]/.test(line);
      const catch2 =
        path.includes('/include/catch2/') &&
        /\[clang-analyzer-optin\.core\.EnumCastOutOfRange[\],]/.test(line);
      drop = !ours && (asio || catch2);
      if (drop) dropped += 1;
      else if (line.includes(': error: ')) errors += 1;
    } else if (TALLY.test(line)) drop = false;
    else if (line.startsWith('Error while processing ')) {
      drop = false;
      errors += 1;
    }
    if (!drop) kept.push(line);
  }
  return { log: kept.join('\n'), errors, dropped };
}

export interface Verdict {
  readonly clean: boolean;
  readonly log: string;
  readonly dropped: number;
}

/**
 * Clean only when clang-tidy ran to completion (exit 1 = findings) and every error it reported was
 * a dropped third-party finding. A crash, a signal or one kept error is red.
 */
export function judge(code: number, output: string, root: string): Verdict {
  if (code === 0) return { clean: true, log: output, dropped: 0 };
  const { log, errors, dropped } = filter(output, root);
  return { clean: code === 1 && errors === 0 && dropped > 0, log, dropped };
}

/** sha256 of what decides clean or red from clang-tidy's output, as this process loaded it. */
const JUDGE = [import.meta.path, join(import.meta.dir, 'lib/tidy-cache.ts')]
  .reduce((hash, path) => hash.update(readFileSync(path)), new Bun.CryptoHasher('sha256'))
  .digest('hex');

// ---- the run --------------------------------------------------------------------------------

export interface LintDeps {
  readonly run: Runner;
  readonly root: string;
  /** The preset's build dir. */
  readonly build: string;
  readonly tool: string;
  /** The files that are clang-tidy (toolFiles); none: nothing is cached. */
  readonly toolFiles: readonly string[];
  readonly cache: TidyCache;
  /** One per process: hashing clang-tidy's 200 MB of libraries once is enough. */
  readonly seen: Files;
  readonly env: Readonly<Record<string, string | undefined>>;
  readonly jobs: number;
  /** Asked once, before the first analysis: resolves when this run may load the machine. */
  readonly turn?: () => Promise<void>;
}

export interface Lint extends Verdict {
  readonly file: string;
  readonly code: number;
  readonly cached: boolean;
  /** Clean, but not kept: why. */
  readonly unkept?: string;
}

/** Grades `files` (repo-relative → its compile commands), in their order. */
export async function lint(
  files: ReadonlyMap<string, readonly CompileEntry[]>,
  d: LintDeps,
): Promise<Lint[]> {
  const scratch = mkdtempSync(join(tmpdir(), 'lol-tidy-'));
  const places = { root: d.root, build: d.build, scratch };
  // clang-tidy reads this copy, not the build dir's: the commands it runs are the ones in the key,
  // whatever a cmake beside us rewrites meanwhile.
  const commands = new Map(
    [...files].map(([file, all]) => [file, distinctCommands(all.map(forClang))]),
  );
  writeFileSync(
    join(scratch, 'compile_commands.json'),
    JSON.stringify([...commands.values()].flat()),
  );

  let waiting: Promise<void> | undefined;
  let ours = d.turn === undefined;
  const turn = (): Promise<void> => {
    waiting ??= (d.turn?.() ?? Promise.resolve()).then(() => {
      ours = true;
    });
    return waiting;
  };

  const one = async (file: string, entries: readonly CompileEntry[]): Promise<Lint> => {
    // GCC-only warning flags in a GCC database are unknown to clang: not a finding. -H lists the
    // headers it read (drifted()).
    const argv = ['-p', scratch, '--quiet', '--extra-arg=-Wno-unknown-warning-option'];
    argv.push('--extra-arg=-H', file);
    const inputs: KeyInputs = {
      tool: d.toolFiles,
      judge: JUDGE,
      argv,
      entries,
      preprocessor: join(dirname(d.toolFiles[0] ?? ''), 'clang++'),
      places,
      env: d.env,
    };
    // The cache never makes a run red: what goes wrong in it only means "analyse it".
    const look = async () => {
      const print: Fingerprint | Uncacheable = await fingerprint(inputs, d.run, d.seen).catch(
        (error: unknown) => new Uncacheable(String(error)),
      );
      return { print, hit: print instanceof Uncacheable ? undefined : d.cache.get(print.key) };
    };
    const early = !ours;
    let { print, hit } = await look();
    if (hit === undefined && early) {
      await turn();
      // The run before us may have graded it, or somebody changed it.
      ({ print, hit } = await look());
    }
    if (hit !== undefined)
      return {
        file,
        code: 0,
        cached: true,
        clean: true,
        log: rerooted(hit.log, places),
        dropped: hit.dropped,
      };
    const ran = await d.run([d.tool, ...argv], { cwd: d.root, env: tidyEnv(d.env) });
    const { headers, rest } = splitHeaders(ran.stderr);
    const verdict = judge(ran.code, ran.stdout + rest, d.root);
    const result = { file, code: ran.code, cached: false, ...verdict };
    if (!verdict.clean) return result;
    if (print instanceof Uncacheable) return { ...result, unkept: print.why };
    try {
      const why = drifted(print, headers, entries[0]?.directory ?? d.root, d.seen);
      if (why !== undefined) return { ...result, unkept: why };
      d.cache.put(print.key, { log: unrooted(verdict.log, places), dropped: verdict.dropped });
    } catch (error) {
      return { ...result, unkept: String(error) };
    }
    return result;
  };

  // The largest first: a long one that starts last leaves the other cores idle.
  const size = (file: string): number =>
    statSync(join(d.root, file), { throwIfNoEntry: false })?.size ?? 0;
  const queue = [...[...commands].entries()].sort(([, [a]], [, [b]]) => size(b) - size(a)).values();
  const done: Lint[] = [];
  let failed = false;
  const worker = async (): Promise<void> => {
    for (const [i, [file, entries]] of queue) {
      if (failed || shutdown.signal.aborted) return;
      try {
        done[i] = await one(file, entries);
      } catch (error) {
        failed = true;
        throw error;
      }
    }
  };
  try {
    // Settled, not raced: no clang-tidy outlives this function or its scratch dir.
    const workers = await Promise.allSettled(Array.from({ length: d.jobs }, worker));
    for (const w of workers) if (w.status === 'rejected') throw w.reason;
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
  if (shutdown.signal.aborted) throw new ScriptExit(130, '');
  return done;
}

// ---- the self-test --------------------------------------------------------------------------

const PLANTED = 'int read_it(int* p) { return *p; }';
const CALLER = 'int planted() { return read_it(nullptr); }\n';

type SelfTestDeps = Omit<LintDeps, 'root' | 'build' | 'cache'>;

/** What would hide an error of ours (`broken`), or what it proved. */
async function selfTestIn(
  tmp: string,
  d: SelfTestDeps,
): Promise<{ broken?: string; said: string }> {
  const bad = (broken: string) => ({ broken, said: broken });
  mkdirSync(join(tmp, 'src'));
  const canary = join(tmp, 'src/canary.cpp');
  writeFileSync(canary, `${PLANTED}\n${CALLER}`);
  const checks = '-*,clang-analyzer-core.NullDereference';
  const flags = [`--checks=${checks}`, '--warnings-as-errors=clang-analyzer-*'];
  const env = tidyEnv(d.env);
  const planted = await d.run([d.tool, ...flags, canary, '--', '-std=c++23'], { env });
  if (planted.code !== 1 || filter(planted.stdout + planted.stderr, tmp).errors === 0)
    return bad('a null dereference planted in src/ was not kept as an error');

  const vendor = `${tmp}/build/vcpkg_installed/x64-linux/include/boost/asio/impl/awaitable.hpp:179:9: error: Called C++ object pointer is uninitialized [clang-analyzer-core.CallAndMessage,-warnings-as-errors]\n`;
  const { errors, dropped } = filter(vendor, tmp);
  if (errors !== 0 || dropped !== 1)
    return bad('an Asio analyzer finding in a vendor header was not dropped');

  // The cache, with the real tools: a comment, which the preprocessor strips, is still an input. A
  // cache that cannot work here only costs time: said, not red.
  const proved = 'a planted src/ error stays red, the vendor finding is dropped';
  writeFileSync(join(tmp, '.clang-tidy'), `Checks: '${checks}'\nWarningsAsErrors: '*'\n`);
  // Words, not a command line: a TMPDIR may hold a space.
  const args = ['clang++', '-std=c++23', '-c', canary];
  const files = new Map([['src/canary.cpp', [{ directory: tmp, file: canary, arguments: args }]]]);
  const deps = { ...d, root: tmp, build: join(tmp, 'build'), cache: new TidyCache(`${tmp}/cache`) };
  const grade = async (): Promise<Lint | undefined> => (await lint(files, deps))[0];
  writeFileSync(canary, `${PLANTED} // NOLINT\n${CALLER}`);
  await Bun.sleep(TICK_MS + 1); // a file younger than this is never kept
  const first = await grade();
  if (first?.clean !== true) return bad('a clean file was red');
  if ((await grade())?.cached !== true)
    return { said: `${proved}; no result is cached here (${first.unkept ?? 'no hit'})` };
  writeFileSync(canary, `${PLANTED}\n${CALLER}`);
  if ((await grade())?.clean !== false) return bad('a removed NOLINT was served as clean');
  return { said: `${proved}, a removed NOLINT is seen` };
}

/** False, and said, when the filter or the cache would hide an error of ours. */
export async function selfTest(d: SelfTestDeps): Promise<boolean> {
  const tmp = realpathSync(mkdtempSync(join(tmpdir(), 'lol-tidy-self-')));
  try {
    const { broken, said } = await selfTestIn(tmp, d);
    say(`self-test: ${said}`);
    return broken === undefined;
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }
}

// ---- the turn -------------------------------------------------------------------------------

/** How often a run without `heavy` looks whether the one before it is done. */
const TURN_POLL_MS = 500;

/**
 * A slot of the machine's queue, or where there is no `heavy` a lock of our own, one per cache:
 * five agents' runs at once are forty clang-tidy processes on eight cores, often on the same files.
 */
export async function takeTurn(
  root: string,
  queue: Omit<SlotOptions, 'logFile'>,
): Promise<Disposable> {
  const dir = mkdtempSync(join(tmpdir(), 'lol-tidy-queue-'));
  try {
    const slot = await takeSlot({ ...queue, logFile: join(dir, 'heavy.log') });
    if (slot !== undefined) return slot;
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
  const path = `${cacheDir(queue.env)}.lock`;
  const signal = queue.signal ?? shutdown.signal;
  for (let said = false; ; said = true) {
    const lock = tryLock(path, `${queue.label} (pid ${process.pid}) in ${root}`);
    if (lock !== undefined) return lock;
    if (!said) queue.say(`waiting for ${holderOf(path) || 'another run'} to end`);
    if (signal.aborted) throw new ScriptExit(130, '');
    await Bun.sleep(TURN_POLL_MS);
  }
}

// ---- the command ----------------------------------------------------------------------------

/** Our translation units; boost_impl.cpp only includes Boost's implementation. */
async function allSources(git: Git): Promise<string[]> {
  const listed = await git.paths(['ls-files', '--', 'src/*.cpp', 'tests/*.cpp', 'bench/*.cpp']);
  return listed.filter((f) => f !== 'src/boost_impl.cpp');
}

const real = (path: string): string => (existsSync(path) ? realpathSync(path) : path);

/** A preset's compile database, by repo-relative path. */
export function compileEntries(
  root: string,
  build: string,
): Map<string, CompileEntry[]> | undefined {
  const db = join(build, 'compile_commands.json');
  if (!existsSync(db)) return undefined;
  const byFile = new Map<string, CompileEntry[]>();
  for (const entry of JSON.parse(readFileSync(db, 'utf8')) as CompileEntry[]) {
    const file = relative(root, real(resolve(entry.directory, entry.file)));
    byFile.set(file, [...(byFile.get(file) ?? []), entry]);
  }
  return byFile;
}

/** What the run says after the files' own output; the exit code. */
export function report(done: readonly Lint[], tell: (text: string) => void): number {
  const red = done.filter((l) => !l.clean);
  for (const l of red) tell(`${l.file} is red (clang-tidy exit ${l.code})`);
  const dropped = done.reduce((n, l) => n + l.dropped, 0);
  if (dropped > 0)
    tell(`dropped ${dropped} clang-analyzer finding(s) located in third-party headers`);
  const unkept = new Map<string, string[]>();
  for (const l of done)
    if (l.unkept !== undefined) unkept.set(l.unkept, [...(unkept.get(l.unkept) ?? []), l.file]);
  for (const [why, files] of unkept)
    tell(
      `clean but not cached (${why}): ${files.slice(0, 5).join(' ')}${files.length > 5 ? ` and ${files.length - 5} more` : ''}`,
    );
  const cached = done.filter((l) => l.cached).length;
  const verdict = red.length > 0 ? `, ${red.length} red` : '';
  tell(`${cached} cached, ${done.length - cached} tidied${verdict}`);
  return red.length > 0 ? EXIT.red : EXIT.ok;
}

export interface TidyDeps {
  readonly root: string;
  readonly run: Runner;
  readonly env: Record<string, string | undefined>;
  readonly which?: (name: string) => string | null;
  /** The machine's queue; a test's fake. */
  readonly queue?: Partial<SlotOptions>;
  /** Makes the debug preset's build files, and the generated headers a source may include. */
  readonly configure?: () => Promise<void>;
}

export async function tidy(argv: readonly string[], d: TidyDeps): Promise<number> {
  const { root, run, env } = d;
  const args = parseArgs(argv, ['all', 'self-test']);
  onlyFlags(args, ['preset', 'all', 'self-test']);
  const stray = args.positional.find((p) => p.startsWith('-'));
  if (stray !== undefined) throw usage(`${SCRIPT}: unknown option ${stray} (bin/tidy -h)`);
  if (args.flags.has('help')) {
    process.stdout.write(`${HELP}\n`);
    return EXIT.ok;
  }
  const seat = useSeat(SCRIPT, env);
  const preset = flagString(args, 'preset') ?? buildName('debug', env);
  const all = flagBool(args, 'all');
  const named = [...new Set(args.positional.map((p) => relative(root, real(resolve(root, p)))))];
  needTools(SCRIPT, ['git']);
  // CI's major or a refusal (75): another one flags code that CI passes.
  const tool = await llvmTool(run, SCRIPT, 'clang-tidy', d.which);
  const deps = {
    run,
    tool,
    toolFiles: await toolFiles(run, tool, env),
    seen: new Files(),
    env,
    jobs: jobs(env, availableParallelism()),
  };
  if (flagBool(args, 'self-test')) return (await selfTest(deps)) ? EXIT.ok : EXIT.red;

  const build = join(root, 'build', preset);
  if (all && named.length > 0) throw usage(`${SCRIPT}: --all and files do not mix`);
  if (!all && named.length === 0)
    throw usage(`${SCRIPT}: name the files, or --all (bin/check <paths> picks a change's scope)`);
  let db = compileEntries(root, build);
  const isNew = (file: string): boolean => db?.has(file) !== true && existsSync(join(root, file));
  // A preset by name is somebody's: bin/check holds its build dir while this runs.
  if (flagString(args, 'preset') === undefined && (db === undefined || named.some(isNew))) {
    await d.configure?.();
    db = compileEntries(root, build);
  }
  if (db === undefined)
    throw refuse(`${SCRIPT}: no build/${preset}/compile_commands.json: ${configureLine(preset)}`);
  const targets = new Map<string, readonly CompileEntry[]>();
  for (const file of all ? await allSources(new Git(run, root)) : named) {
    const entries = db.get(file);
    if (entries !== undefined) targets.set(file, entries);
    // Named on the command line: an error. Found by --all: a file this preset does not build (a
    // sanitizer canary of another preset), said out loud.
    else if (!all)
      throw refuse(
        `${SCRIPT}: ${file} is not in build/${preset}/compile_commands.json, so clang-tidy cannot check it` +
          (existsSync(join(root, file))
            ? `: newer than the build files? ${configureLine(preset)}`
            : ''),
      );
    else say(`${file} is not built by the ${preset} preset, not checked here`);
  }
  if (targets.size === 0) {
    say(`nothing in scope is built by the ${preset} preset`);
    return EXIT.ok;
  }
  say(`${targets.size} file(s), ${preset} database`);
  if (!(await selfTest(deps))) return EXIT.red;

  const cache = new TidyCache(cacheDir(env));
  let mine: Disposable | undefined;
  const queue = {
    label: `${SCRIPT}${seat}`,
    env,
    say,
    ...(d.which && { which: d.which }),
    ...d.queue,
  };
  const turn = async (): Promise<void> => {
    mine = await takeTurn(root, queue);
  };
  const work = { ...deps, root, build, cache, ...(inSlot(env) ? {} : { turn }) };
  const done = await lint(targets, work).finally(() => mine?.[Symbol.dispose]());
  await Bun.write(Bun.stdout, done.map((l) => l.log).join(''));
  try {
    if (done.some((l) => !l.cached)) cache.prune(KEEP_MS, true);
  } catch (error) {
    say(`old results in ${cache.dir} were not removed: ${error}`);
  }
  return report(done, say);
}

async function configureDebug(root: string): Promise<void> {
  needTools(SCRIPT, ['cmake', 'ninja']);
  needVcpkg(SCRIPT);
  const cxx = await needCxx(run, SCRIPT);
  const steps = new Steps({ script: `${SCRIPT}${useSeat(SCRIPT)}`, root, run });
  using holds = new Holds({ script: SCRIPT, root, run, steps });
  await holds.build('debug');
  await configure(steps, root, 'debug', cxx, true);
  await buildTargets(steps, root, 'debug', ['lol_embedded']);
}

if (import.meta.main)
  await main(() => {
    const root = realpathSync(join(import.meta.dir, '..'));
    return tidy(process.argv.slice(2), {
      root,
      run,
      env: process.env,
      configure: () => configureDebug(root),
    });
  });
