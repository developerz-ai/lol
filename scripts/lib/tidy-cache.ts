// bin/tidy's cache of clean results. clang-tidy costs two to three times the compile of the same file
// (6.9 s of CPU for src/lol/store/kv.cpp); a hit, which preprocesses it, takes a second. So a file whose
// every input is the one that was clean before is not analysed again.
//
// A missing input is a false clean, which is worse than no cache. fingerprint() is the one place
// that lists them, and drifted() proves after each run that the list was whole. When either cannot
// tell, the file is analysed and not stored. A red result is never stored.

import {
  closeSync,
  existsSync,
  mkdirSync,
  openSync,
  readdirSync,
  readFileSync,
  readSync,
  realpathSync,
  renameSync,
  rmSync,
  statSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import type { Runner } from './exec';

type Env = Readonly<Record<string, string | undefined>>;

/** One entry of compile_commands.json. */
export interface CompileEntry {
  readonly directory: string;
  readonly file: string;
  readonly command?: string;
  readonly arguments?: readonly string[];
  readonly output?: string;
}

const sha256 = (data: string): string => new Bun.CryptoHasher('sha256').update(data).digest('hex');

// ---- the environment ------------------------------------------------------------------------

/** Read by Clang's header search or by the loader that picks libclang: their values are in the key. */
export const ENV_IN_KEY = [
  'CPATH',
  'C_INCLUDE_PATH',
  'CPLUS_INCLUDE_PATH',
  'LD_LIBRARY_PATH',
] as const;
/** Needed to run at all; what the driver derives from them shows in its -v output, in the key. */
const ENV_PASSED = ['HOME', 'PATH', 'TMPDIR'] as const;

/**
 * The environment clang-tidy and the preprocessor get, as changes to `env`: the names above and
 * nothing else. A variable nobody listed (CCC_OVERRIDE_OPTIONS, SOURCE_DATE_EPOCH, one of a later
 * Clang) cannot change a verdict, because neither ever sees it.
 */
export function tidyEnv(env: Env): Record<string, string | undefined> {
  const kept = new Set<string>([...ENV_IN_KEY, ...ENV_PASSED]);
  return Object.fromEntries(Object.keys(env).map((k) => [k, kept.has(k) ? env[k] : undefined]));
}

// ---- the preprocessor -----------------------------------------------------------------------

/** A compile database `command` as words: the POSIX quoting CMake writes and clang-tidy reads. */
export function words(command: string): string[] {
  const out: string[] = [];
  let word = '';
  let started = false;
  let quote = '';
  for (let i = 0; i < command.length; i += 1) {
    const c = command[i] ?? '';
    if (quote !== '' && c === quote) quote = '';
    else if (c === '\\' && quote !== "'") {
      i += 1;
      word += command[i] ?? '';
      started = true;
    } else if (quote !== '') word += c;
    else if (c === '"' || c === "'") {
      quote = c;
      started = true;
    } else if (!/\s/.test(c)) {
      word += c;
      started = true;
    } else if (started) {
      out.push(word);
      word = '';
      started = false;
    }
  }
  return started ? [...out, word] : out;
}

const WITH_VALUE = new Set(['-o', '-MF', '-MT', '-MQ']);
const ALONE = new Set(['-c', '-MD', '-MMD', '-MP']);

/** The compile's flags without its outputs (clang-tidy drops the same ones): the object file and
 * ninja's own dependency file are never written by a lint. */
export function preprocessFlags(argv: readonly string[]): string[] {
  const out: string[] = [];
  for (let i = 1; i < argv.length; i += 1) {
    const arg = argv[i] ?? '';
    if (WITH_VALUE.has(arg)) i += 1;
    else if (!ALONE.has(arg)) out.push(arg);
  }
  return out;
}

const argvOf = (entry: CompileEntry): readonly string[] =>
  entry.arguments ?? words(entry.command ?? '');

/**
 * What a build says and clang-tidy must not hear: an option only GCC has, which clang refuses to
 * run with (an unknown -W only warns), and -Werror: what is an error stands in .clang-tidy, and a
 * NOLINT does nothing to an error of the compiler's.
 */
const NOT_FOR_TIDY: ReadonlySet<string> = new Set(['-fno-range-for-ext-temps', '-Werror']);

/** The entry as clang-tidy can read it. */
export function forClang(entry: CompileEntry): CompileEntry {
  const argv = argvOf(entry);
  if (!argv.some((arg) => NOT_FOR_TIDY.has(arg))) return entry;
  const { command: _, ...rest } = entry;
  return { ...rest, arguments: argv.filter((arg) => !NOT_FOR_TIDY.has(arg)) };
}

/**
 * One entry per way the file is compiled. A source that several targets share (the fuzz corpora's
 * replay_main.cpp: 13) has an entry in each, which differ only in the object they write, and
 * clang-tidy would analyse it once per entry.
 */
export function distinctCommands(entries: readonly CompileEntry[]): CompileEntry[] {
  const ways = new Map<string, CompileEntry>();
  for (const entry of entries) {
    const argv = argvOf(entry);
    const way = JSON.stringify([entry.directory, argv[0], preprocessFlags(argv)]);
    if (!ways.has(way)) ways.set(way, entry);
  }
  return [...ways.values()];
}

/** The files a make-style dependency file names (after its target). */
export function depfilePaths(text: string): string[] {
  const body = text.slice(text.indexOf(':') + 1).replace(/\\\r?\n/g, ' ');
  return (body.match(/(?:\\.|\$\$|[^\s\\])+/g) ?? []).map((p) =>
    p.replace(/\\([ #\\])/g, '$1').replaceAll('$$', '$'),
  );
}

// ---- the files ------------------------------------------------------------------------------

interface Look {
  readonly hash: string;
  /** Changes with any write, rename or replacement of the file. */
  readonly stamp: string;
  /** False when it changed so recently that another write could leave the same stamp. */
  readonly settled: boolean;
}

/** Longer than a filesystem's timestamp tick (at most 10 ms on Linux). */
export const TICK_MS = 100;

/** File hashes, each file read once per run: its translation units share most of their headers. */
export class Files {
  private readonly seen = new Map<string, Look>();
  private readonly buffer = new Uint8Array(1 << 20);

  private hash(path: string): string {
    const hash = new Bun.CryptoHasher('sha256');
    const fd = openSync(path, 'r');
    try {
      for (let n = readSync(fd, this.buffer); n > 0; n = readSync(fd, this.buffer))
        hash.update(this.buffer.subarray(0, n));
    } finally {
      closeSync(fd);
    }
    return hash.digest('hex');
  }

  /** undefined: no such file. */
  look(path: string): Look | undefined {
    const st = statSync(path, { bigint: true, throwIfNoEntry: false });
    if (st === undefined || !st.isFile()) return undefined;
    const stamp = `${st.dev}:${st.ino}:${st.size}:${st.mtimeNs}:${st.ctimeNs}`;
    const before = this.seen.get(path);
    if (before?.stamp === stamp) return before;
    const settled = Date.now() - Number(st.ctimeMs) > TICK_MS;
    const now = { hash: this.hash(path), stamp, settled };
    if (settled) this.seen.set(path, now);
    return now;
  }
}

/** Read in the directory of every file, then its parents'. (.clang-tidy-ignore: LLVM 20 and on.) */
const RULE_FILES = ['.clang-tidy', '.clang-tidy-ignore'];

/** lol's own path pattern: what it can match on in a checkout's path is in PATTERN_DIRS. */
const KNOWN_FILTER = "HeaderFilterRegex: '.*/(src/lol|tests)/.*'";

/**
 * True when a rule file may hold a path pattern other than KNOWN_FILTER (another header filter, an
 * option that takes headers, anything with a slash): it may match on the checkout's own path.
 */
const patterned = (name: string, text: string): boolean =>
  name !== '.clang-tidy' ||
  text.split('\n').some((l) => l !== KNOWN_FILTER && !/^\s*#/.test(l) && /header|\//i.test(l));

/** The rule files that govern a snapshot's files, each as it was when the snapshot looked. */
class Rules {
  readonly stamps: string[] = [];
  settled = true;
  patterned = false;
  private readonly known = new Map<string, readonly string[]>();

  constructor(private readonly files: Files) {}

  /**
   * Those of `dir`: the nearest first, up to /, because `InheritParentConfig` (or an empty nearest
   * one) goes on to the next. By content, a repeat counted once: a worktree sits under the main
   * checkout, whose .clang-tidy above its own identical one changes nothing.
   */
  of(dir: string): readonly string[] {
    const before = this.known.get(dir);
    if (before !== undefined) return before;
    const up = dirname(dir);
    const above = up === dir ? [] : this.of(up);
    const mine = RULE_FILES.flatMap((name) => this.read(dir, name));
    const repeat = mine.every((m, i) => m === above[i]);
    const rules = repeat ? above : [...mine, ...above];
    this.known.set(dir, rules);
    return rules;
  }

  private read(dir: string, name: string): string[] {
    const path = join(dir, name);
    const found = this.files.look(path);
    if (found === undefined) return [];
    this.stamps.push(`${path} ${found.stamp}`);
    this.settled &&= found.settled;
    this.patterned ||= patterned(name, readFileSync(path, 'utf8'));
    return [`${name}:${found.hash}`];
  }
}

interface Snapshot {
  /** Per file: its path, its content, the rules that govern it. */
  readonly rows: readonly (readonly [string, string, string])[];
  /** Of every file and every rule file: one edited and put back has the same content, not this. */
  readonly stamps: readonly string[];
  readonly settled: boolean;
  /** A rule file may match on the checkout's own path. */
  readonly patterned: boolean;
}

/** undefined: one of them is gone. */
function snapshot(paths: readonly string[], files: Files): Snapshot | undefined {
  const rules = new Rules(files);
  const rows: [string, string, string][] = [];
  const stamps: string[] = [];
  let settled = true;
  for (const path of paths) {
    const found = files.look(path);
    if (found === undefined) return undefined;
    rows.push([path, found.hash, rules.of(dirname(path)).join(' ')]);
    stamps.push(found.stamp);
    settled &&= found.settled;
  }
  return {
    rows,
    stamps: [...stamps, ...rules.stamps],
    settled: settled && rules.settled,
    patterned: rules.patterned,
  };
}

// ---- the key --------------------------------------------------------------------------------

/**
 * A checkout's own paths out of a text, so worktrees and seats' build dirs share results. NUL
 * cannot occur in a path or an argument, so no other text turns into the same one.
 */
export function unrooted(text: string, places: Places): string {
  const mark = (t: string, path: string, name: string): string =>
    t.replace(
      new RegExp(`${path.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}(?=[/"'\\\\\\s]|$)`, 'g'),
      () => `\0${name}`,
    );
  // The build dir and the scratch dir first: they may lie inside the checkout.
  const inner = mark(mark(text, places.scratch, 'scratch'), places.build, 'build');
  return mark(inner, places.root, 'root');
}

/** The other way: this checkout's paths into a text unrooted() made. */
export const rerooted = (text: string, places: Places): string =>
  text.replaceAll('\0build', places.build).replaceAll('\0root', places.root);

export interface Places {
  readonly root: string;
  /** The preset's build dir, the one that holds compile_commands.json. */
  readonly build: string;
  /** This run's temp dir. */
  readonly scratch: string;
}

/**
 * The directory names a known path pattern matches on: src/lol and tests in KNOWN_FILTER, include
 * in bin/tidy's third-party filter. A checkout under a directory so named (~/src/lol) is judged by
 * its own path.
 */
const PATTERN_DIRS = /\/(src|tests|include)(\/|$)/;

const MARKER = /^# \d+ "/;
const LOCATION = /source_location|__builtin_FILE/;
/** The standard library: it defines source_location, and in C++23 none of it asks a caller for one. */
const STANDARD = /\/c\+\+\/(\d+|v1)\//;

/** 30 times the longest line of lol's units (a Boost macro, 131 KB). */
const LONGEST_LINE = 4 << 20;

/**
 * A preprocessed text's hash, without this checkout's own paths, and which of those the code can
 * read (`sizeof(__FILE__)` may decide a static_assert): one that stands outside a line marker, or,
 * when anything but the standard library mentions a source_location (as a default argument it is
 * the caller's), the one its callers lie in. Read in pieces: a unit expands to 10 MB, and every
 * worker has one. undefined: a line longer than LONGEST_LINE.
 */
function digest(
  path: string,
  places: Places,
): { hash: string; reads: ReadonlySet<string> } | undefined {
  const hash = new Bun.CryptoHasher('sha256');
  const reads = new Set<string>();
  let standard = false;
  let generated = false;
  let located = false;
  const take = (lines: string): void => {
    const text = unrooted(lines, places);
    hash.update(text);
    for (const line of text.split('\n')) {
      if (MARKER.test(line)) {
        standard = STANDARD.test(line);
        generated ||= line.includes('"\0build');
      } else {
        if (line.includes('\0root')) reads.add(places.root);
        if (line.includes('\0build')) reads.add(places.build);
        located ||= !standard && LOCATION.test(line);
      }
    }
  };
  const decoder = new TextDecoder();
  const buffer = new Uint8Array(1 << 20);
  const fd = openSync(path, 'r');
  try {
    let rest = '';
    for (let n = readSync(fd, buffer); n > 0; n = readSync(fd, buffer)) {
      rest += decoder.decode(buffer.subarray(0, n), { stream: true });
      const whole = rest.lastIndexOf('\n') + 1; // no path crosses a line
      take(rest.slice(0, whole));
      rest = rest.slice(whole);
      if (rest.length > LONGEST_LINE) return undefined;
    }
    take(rest + decoder.decode());
  } finally {
    closeSync(fd);
  }
  if (located) reads.add(places.root);
  if (located && generated) reads.add(places.build);
  return { hash: hash.digest('hex'), reads };
}

export interface KeyInputs {
  /** clang-tidy itself and the LLVM libraries it loads. */
  readonly tool: readonly string[];
  /** sha256 of the scripts that judge its output (tidy-judge.ts, this file). */
  readonly judge: string;
  /** clang-tidy's own command line. */
  readonly argv: readonly string[];
  /** Every compile command clang-tidy is given for the file. */
  readonly entries: readonly CompileEntry[];
  /** The clang++ of clang-tidy's own install. */
  readonly preprocessor: string;
  readonly places: Places;
  readonly env: Env;
}

export interface Fingerprint {
  readonly key: string;
  /** Every file the translation unit reads. */
  readonly paths: readonly string[];
  /** Those and clang-tidy's own files. */
  readonly watched: readonly string[];
  readonly snapshot: Snapshot;
}

/** Why a file's result cannot be reused: it is analysed on every run. */
export class Uncacheable {
  constructor(readonly why: string) {}
}

/**
 * Everything clang-tidy's verdict on one file depends on, and why each is in the key. Change one
 * and the key changes: scripts/lib/tidy-cache.test.ts has a test per input.
 *
 *   text     the preprocessed translation unit, line markers included: what `#if`, `__has_include`,
 *            the header search order, predefined macros and -D made of the files below.
 *            `__clang_analyzer__` is defined because clang-tidy defines it.
 *   driver   the driver's -v output: the flags, target and header directories Clang derived from
 *            the command and the machine (its GCC, a Clang config file).
 *   files    each file it read, the source first: path, raw bytes, and the .clang-tidy files that
 *            govern its directory. Raw bytes, of system and third-party headers too, because the
 *            text has no comments (a NOLINT, an argument's name, a fallthrough mark) and no macro
 *            definitions, and an analyzer finding can sit in any header. The rules per file, not
 *            only for the source: identifier-naming reads the ones beside each declaration. And
 *            each file a flag names (a response file, a plugin), and a Clang config file beside
 *            the compiler the command names, where clang-tidy's driver looks for one.
 *   commands every compile command of the file, whole: warning flags and defines the text does not
 *            show. All of them, because clang-tidy runs each.
 *   argv     clang-tidy's own flags.
 *   tool     the bytes of clang-tidy and of its libclang/libLLVM: a distro's rebuild changes
 *            checks without changing `--version`, and the version is in the bytes.
 *   judge    the scripts that turn its output into clean or red.
 *   env      ENV_IN_KEY; nothing else reaches the process (tidyEnv).
 *   place    the checkout's and the build dir's own path, when it can decide: a path pattern could
 *            match on it (PATTERN_DIRS, `patterned`), or the code can read it (digest). Otherwise
 *            they are left out, so worktrees share results. A unit with Catch2 (__FILE__ in every
 *            case) or Boost.System (source_location) shares only between one checkout's build dirs.
 *
 * Not in the key: .clang-format (`FormatStyle: file` formats fixes, never a finding), libc and
 * libstdc++'s own .so (they run the tool, they do not decide), the clock (clang-tidy has no time
 * limit; __DATE__ is in the text), the number of jobs.
 *
 * Not seen: a .clang-tidy that did not exist before a run and does not after it. Only its
 * directory's time tells, and that moves with every save an agent's or an editor's rename makes
 * beside it, which would refuse most results of a busy checkout. Under this and whatever else is
 * missing here lies the nightly: it reads no stored result (ci.yml, TIDY_READS).
 */
export async function fingerprint(
  i: KeyInputs,
  run: Runner,
  files: Files,
): Promise<Fingerprint | Uncacheable> {
  if (i.tool.length === 0) return new Uncacheable('which clang-tidy runs cannot be told');
  const units: { text: string; driver: string }[] = [];
  const own = new Set<string>();
  const read: string[] = [];
  for (const entry of i.entries) {
    const argv = argvOf(entry);
    const flags = preprocessFlags(argv);
    const out = join(i.places.scratch, crypto.randomUUID());
    const [text, deps] = [`${out}.i`, `${out}.d`];
    // The outputs of this run last, so no flag of the compile wins over them.
    const command = [i.preprocessor, ...flags, '-Wno-unknown-warning-option'];
    // -MT: the default target is the output's name, escaped as in no other place of the -v output.
    command.push('-D__clang_analyzer__', '-E', '-v', '-MD', '-MT', 'unit', '-MF', deps, '-o', text);
    const pre = await run(command, { cwd: entry.directory, env: tidyEnv(i.env) });
    if (pre.code !== 0 || !existsSync(deps) || !existsSync(text))
      return new Uncacheable(`the preprocessor failed (exit ${pre.code})`);
    // The temp names of this run's own files are not the driver's doing.
    const driver = unrooted(pre.stderr.replaceAll(out, ''), i.places);
    const expanded = digest(text, i.places);
    rmSync(text);
    if (expanded === undefined) return new Uncacheable('its text has a line over 4 MiB');
    units.push({ text: expanded.hash, driver: sha256(driver) });
    for (const path of expanded.reads) own.add(path);
    const at = (path: string): string => resolve(entry.directory, path);
    read.push(...depfilePaths(readFileSync(deps, 'utf8')).map(at));
    rmSync(deps);
    const named = flags.map((flag) => at(flag.replace(/^(@|[^=/]*=)/, '')));
    const compilerDir = dirname(at(argv[0] ?? ''));
    const beside = existsSync(compilerDir) ? readdirSync(compilerDir) : [];
    const configs = beside.filter((f) => f.endsWith('.cfg')).map((f) => join(compilerDir, f));
    read.push(...[...named, ...configs].filter((path) => files.look(path) !== undefined));
  }
  const paths = [...new Set(read)];
  // The tool is watched like the sources: a package upgrade may replace it during the run.
  const now = snapshot([...paths, ...i.tool], files);
  if (now === undefined) return new Uncacheable('a file it reads is gone');
  const inputs = {
    units,
    files: now.rows
      .slice(0, paths.length)
      .map(([path, hash, rules]) => [unrooted(path, i.places), hash, rules]),
    commands: i.entries.map((e) => unrooted(JSON.stringify(e), i.places)),
    argv: unrooted(JSON.stringify(i.argv), i.places),
    tool: now.rows.slice(paths.length).map(([, hash]) => hash),
    judge: i.judge,
    env: ENV_IN_KEY.map((name) => i.env[name] ?? null),
    place: [i.places.root, i.places.build].filter(
      (p) => now.patterned || PATTERN_DIRS.test(p) || own.has(p),
    ),
  };
  return {
    key: sha256(JSON.stringify(inputs)),
    paths,
    watched: [...paths, ...i.tool],
    snapshot: now,
  };
}

const HEADER_LINE = /^\.+ (.+)$/;

/** clang-tidy's stderr with `-H`: the headers it read, and the rest. */
export function splitHeaders(stderr: string): { headers: string[]; rest: string } {
  const headers: string[] = [];
  const rest = stderr
    .split('\n')
    .filter((line) => {
      const header = HEADER_LINE.exec(line)?.[1];
      if (header !== undefined) headers.push(header);
      return header === undefined;
    })
    .join('\n');
  return { headers, rest };
}

/** `path` without links; as it is when nothing is there. */
export const real = (path: string): string => {
  try {
    return realpathSync.native(path);
  } catch {
    return path;
  }
};

/**
 * Asked after clang-tidy ran, before its result is stored: did it read exactly what the key was
 * made of? Why not, or undefined when it did. In a shared checkout a file is edited while it is
 * analysed; and clang-tidy's own list of headers (`-H`) proves the preprocessor saw them all.
 */
export function drifted(
  before: Fingerprint,
  headers: readonly string[],
  directory: string,
  files: Files,
): string | undefined {
  if (before.paths.length > 1 && headers.length === 0) return 'clang-tidy listed no header';
  const known = new Set(before.paths);
  const missed = headers.map((h) => resolve(directory, h)).filter((h) => !known.has(h));
  if (missed.length > 0) {
    const targets = new Set(before.paths.map(real));
    const unseen = missed.find((h) => !targets.has(real(h)));
    if (unseen !== undefined) return `the key does not cover ${unseen}`;
  }
  const now = snapshot(before.watched, files);
  if (now === undefined || !before.snapshot.settled || !Bun.deepEquals(now, before.snapshot))
    return 'a file it reads changed meanwhile';
  return undefined;
}

/**
 * The files that are clang-tidy: the program and the LLVM libraries it loads. Empty when that
 * cannot be told (a wrapper script runs something else): then nothing is cached.
 */
export async function toolFiles(run: Runner, tool: string, env: Env): Promise<string[]> {
  const program = real(tool);
  if (!existsSync(program)) return [];
  const magic = new Uint8Array(await Bun.file(program).slice(0, 4).arrayBuffer());
  if (Buffer.from(magic).toString('latin1') !== '\x7fELF') return [];
  const ldd = await run(['ldd', program], { env: tidyEnv(env) });
  const fixed = /not a dynamic executable|statically linked/.test(ldd.stdout + ldd.stderr);
  if (ldd.code !== 0 && !fixed) return [];
  const libs = [...ldd.stdout.matchAll(/=> (\/.*\/lib(?:clang|LLVM)[^/]*) \(0x/g)].map(
    (m) => m[1] ?? '',
  );
  return [program, ...libs.map(real)];
}

// ---- the store ------------------------------------------------------------------------------

/** What a clean file printed. */
export interface CleanResult {
  /** Its output (warnings that do not gate), replayed on a hit. */
  readonly log: string;
  /** Third-party findings the filter dropped. */
  readonly dropped: number;
}

export const KEEP_MS = 14 * 86_400_000;

export const cacheDir = (env: Env = process.env): string =>
  join(env['XDG_CACHE_HOME'] || join(env['HOME'] ?? '', '.cache'), 'lol-tidy');

/**
 * One file per clean result, `<2 hex>/<62 hex>` of its key. Any number of processes, checkouts and
 * restored CI caches may write the same directory: an entry appears whole (rename) or not at all,
 * names its own key, and a torn one is a miss.
 */
export class TidyCache {
  constructor(readonly dir: string) {}

  private path(key: string): string {
    return join(this.dir, key.slice(0, 2), key.slice(2));
  }

  get(key: string): CleanResult | undefined {
    const path = this.path(key);
    let entry: unknown;
    try {
      entry = JSON.parse(readFileSync(path, 'utf8'));
    } catch {
      return undefined; // absent, or torn by a full disk or a crash: analysed again, then rewritten
    }
    const { key: named, log, dropped } = (entry ?? {}) as Record<string, unknown>;
    if (named !== key || typeof log !== 'string' || typeof dropped !== 'number') return undefined;
    try {
      utimesSync(path, new Date(), new Date()); // its last use, for prune()
    } catch {
      // Pruned by another process this instant, or a read-only cache: the result is as good.
    }
    return { log, dropped };
  }

  /** Throws when the directory cannot be written. */
  put(key: string, result: CleanResult): void {
    const path = this.path(key);
    const partial = `${path}.${process.pid}.${crypto.randomUUID().slice(0, 8)}`;
    mkdirSync(dirname(path), { recursive: true });
    try {
      writeFileSync(partial, JSON.stringify({ key, ...result }));
      renameSync(partial, path);
    } catch (error) {
      rmSync(partial, { force: true });
      throw error;
    }
  }

  /** Counts the results; with `remove`, deletes the ones unused for `keepMs`. */
  prune(keepMs: number, remove: boolean, now = Date.now()): { kept: number; stale: number } {
    let kept = 0;
    let stale = 0;
    if (!existsSync(this.dir)) return { kept, stale };
    for (const name of readdirSync(this.dir, { recursive: true, encoding: 'utf8' })) {
      const path = join(this.dir, name);
      const st = statSync(path, { throwIfNoEntry: false }); // another process may prune too
      if (st === undefined || !st.isFile()) continue;
      if (now - st.mtimeMs <= keepMs) {
        kept += 1;
        continue;
      }
      stale += 1;
      if (remove) rmSync(path, { force: true });
    }
    return { kept, stale };
  }
}
