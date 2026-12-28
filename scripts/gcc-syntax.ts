// bun scripts/gcc-syntax.ts <g++> <build dir> <file>...: the changed files as another GCC reads
// them. CI builds with GCC 14; a newer one here accepts what that one refuses (a header that used
// to come in through another, a temporary that ends before a range-for does), and Clang has none of
// GCC's own warnings. bin/check <paths> runs this where a second GCC is installed, and
// bin/check --syntax <paths> runs nothing else.

import { realpathSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { compileEntries } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red, refuse, ScriptExit, shutdown, usage } from './lib/exit';
import { Git } from './lib/git';
import { includers } from './lib/includes';
import { type CompileEntry, preprocessFlags, words } from './lib/tidy-cache';
import { jobs } from './lib/toolchain';

export const HELP = `Usage: bun scripts/gcc-syntax.ts <g++> <build dir> <file>...
Checks each .cpp and .hpp (repo-relative) with <g++> -fsyntax-only -Werror, on the build's own flags;
a header alone, so what it needs and does not include is missing. A file the build does not know (a new
one) is read on the flags of the one nearest to it in the tree; where nothing below its top directory
is built, it is named and not checked. Syntax only: a warning that needs the optimizer
(maybe-uninitialized, null-dereference) is CI's to find, because it differs between GCC's majors.
Used by bin/check <paths> and bin/check --syntax <paths>, which picks the compiler and the build dir.

Env:   LOL_JOBS parallel compilers (default: the cores)

Exit codes: 0 every file passes · 1 a file is refused · 64 bad usage · 75 no compile database`;

/** The GCC whose verdict counts: ci.yml's gcc legs (ci-parity.test.ts holds the two together). */
export const CI_GCC = 14;

/**
 * The best stand-ins for it, best first. An older one before a newer: what CI refuses and a newer
 * GCC accepts, an older one mostly refuses too.
 */
const STAND_INS = [CI_GCC, 13, 15, 16];

/** CMakeLists.txt's flags for GNU alone: a compile database of Clang's does not have them. */
export const GNU_WARNINGS = ['-Wduplicated-cond', '-Wlogical-op', '-Wuseless-cast'];

/** From GCC 15 on (CMakeLists.txt says why it is set); an older one refuses the name. */
const EXT_TEMPS = '-fno-range-for-ext-temps';

/** The headers GCC 13's library lacks, declared. */
const STUBS = join(import.meta.dir, 'stubs/gcc13');

/** A GCC's major version; undefined for Clang, or when it does not run. */
export async function gccMajor(runner: Runner, cxx: string): Promise<number | undefined> {
  if (/clang/.test(cxx)) return undefined;
  const said = await runner([cxx, '-dumpversion']);
  const major = Number.parseInt(said.stdout, 10);
  return said.code === 0 && !Number.isNaN(major) ? major : undefined;
}

export interface SecondGcc {
  /** The compiler to ask, when one is needed and there is one. */
  readonly cxx?: string;
  /** Said in the summary instead. */
  readonly note?: string;
}

/** The line that installs CI's. On a Mac the compiler of the build is a Clang: installCxx's. */
export const installGcc = (platform: string = process.platform): string =>
  platform === 'darwin' ? `brew install gcc@${CI_GCC}` : `sudo apt-get install -y g++-${CI_GCC}`;

/** Which GCC reads the change a second time, beside the build's `cxx`. */
export async function secondGcc(
  runner: Runner,
  cxx: string,
  which: (name: string) => string | null = (name) =>
    Bun.which(name, { PATH: process.env['PATH'] ?? '' }),
): Promise<SecondGcc> {
  const built = await gccMajor(runner, cxx);
  if (built === CI_GCC) return {};
  // A distro's only GCC may have no number in its name.
  const plain = which('g++') === null ? undefined : await gccMajor(runner, 'g++');
  for (const major of STAND_INS) {
    if (major === built) continue;
    if (which(`g++-${major}`) !== null) return { cxx: `g++-${major}` };
    if (major === plain) return { cxx: 'g++' };
  }
  return {
    note: `built with ${cxx} and no other GCC is here: what only GCC ${CI_GCC} refuses is CI's to find (bin/ci gcc-${CI_GCC})`,
  };
}

/**
 * The command that checks `entry`'s source, or `header` alone on that source's flags: included into
 * nothing, so what it needs and does not include is missing.
 */
export function syntaxCommand(
  cxx: string,
  major: number,
  entry: CompileEntry,
  header?: string,
): string[] {
  const flags = preprocessFlags(entry.arguments ?? words(entry.command ?? '')).filter(
    (arg) => (major >= 15 || arg !== EXT_TEMPS) && (header === undefined || arg !== entry.file),
  );
  const alone = header === undefined ? [] : ['-include', header, '-x', 'c++', '/dev/null'];
  return [
    cxx,
    '-fsyntax-only',
    '-Werror',
    ...GNU_WARNINGS,
    ...flags,
    '-idirafter',
    STUBS,
    ...alone,
  ];
}

export interface Unit {
  readonly file: string;
  readonly entry: CompileEntry;
}

/**
 * For a file the build does not know (made since, or a header nothing includes): the entry of the one
 * nearest to it, with this file in its place. Of its own directory, else of the one with which it
 * shares the most of its path; none when that is not even the top directory.
 */
function borrowed(
  file: string,
  db: ReadonlyMap<string, readonly CompileEntry[]>,
): CompileEntry | undefined {
  const dirs = dirname(file).split('/');
  let best: { other: string; entry: CompileEntry; shared: number; depth: number } | undefined;
  for (const [other, [entry]] of db) {
    const theirs = dirname(other).split('/');
    const apart = dirs.findIndex((d, i) => d !== theirs[i]);
    const [shared, depth] = [apart === -1 ? dirs.length : apart, theirs.length];
    if (entry === undefined || shared === 0 || !entry.file.endsWith(`/${other}`)) continue;
    const nearer =
      best === undefined || shared > best.shared || (shared === best.shared && depth < best.depth);
    if (nearer) best = { other, entry, shared, depth };
  }
  if (best === undefined) return undefined;
  const { other, entry } = best;
  const own = `${entry.file.slice(0, -other.length)}${file}`;
  const argv = entry.arguments ?? words(entry.command ?? '');
  return {
    directory: entry.directory,
    file: own,
    arguments: argv.map((a) => (a === entry.file ? own : a)),
  };
}

/** Each file with the flags it is read with; `skipped`: those for which nothing built has any. */
export function units(
  files: readonly string[],
  db: ReadonlyMap<string, readonly CompileEntry[]>,
  sources: ReadonlyMap<string, string>,
): { units: Unit[]; skipped: string[] } {
  const found: Unit[] = [];
  const skipped: string[] = [];
  for (const file of files) {
    const compiled = file.endsWith('.cpp') ? [file] : includers([file], sources);
    const entry = compiled.flatMap((f) => db.get(f) ?? [])[0] ?? borrowed(file, db);
    if (entry === undefined) skipped.push(file);
    else found.push({ file, entry });
  }
  return { units: found, skipped };
}

/** The files the compiler refuses, with what it said. */
export async function refusals(
  runner: Runner,
  root: string,
  gcc: { readonly cxx: string; readonly major: number },
  todo: readonly Unit[],
  slots: number,
): Promise<{ file: string; said: string }[]> {
  const refused: { file: string; said: string }[] = [];
  const queue = todo.values();
  const worker = async (): Promise<void> => {
    for (const { file, entry } of queue) {
      if (shutdown.signal.aborted) return;
      const header = file.endsWith('.cpp') ? undefined : join(root, file);
      const argv = syntaxCommand(gcc.cxx, gcc.major, entry, header);
      const r = await runner(argv, { cwd: entry.directory });
      if (r.code !== 0) refused.push({ file, said: r.stderr });
    }
  };
  await Promise.all(Array.from({ length: slots }, worker));
  return refused;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const [cxx = '', build = '', ...files] = args.positional;
    const major = cxx === '' ? undefined : await gccMajor(run, cxx);
    if (major === undefined || files.length === 0)
      throw usage(
        `gcc-syntax: want <g++> <build dir> <file>..., got ${args.positional.join(' ') || 'nothing'}`,
      );
    const root = realpathSync(join(import.meta.dir, '..'));
    const db = compileEntries(root, resolve(build));
    if (db === undefined) throw refuse(`gcc-syntax: no compile_commands.json in ${build}`);
    const todo = units(files, db, await new Git(run, root).sources());
    for (const file of todo.skipped)
      process.stdout.write(`gcc-syntax: nothing built is near ${file}: not checked\n`);
    const refused = await refusals(
      run,
      root,
      { cxx, major },
      todo.units,
      jobs(process.env, availableParallelism()),
    );
    if (shutdown.signal.aborted) throw new ScriptExit(130, '');
    for (const { said } of refused) process.stdout.write(said);
    if (refused.length > 0) throw red(`gcc-syntax: ${cxx} refuses ${refused.length} file(s)`);
    process.stdout.write(`gcc-syntax: ${cxx} passes ${todo.units.length} file(s)\n`);
    return EXIT.ok;
  });
}
