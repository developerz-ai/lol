// bin/check: the gate. CI runs exactly this, split into legs by stage (bin/ci <leg> reproduces
// one locally). Heavy steps queue through `heavy` on a shared box by themselves.

import { existsSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { basename, join, relative, resolve } from 'node:path';
import { flagBool, flagString, onlyFlags, parseArgs } from './lib/args';
import {
  build,
  buildDir,
  buildName,
  compiledFiles,
  compileEntries,
  configure,
  provenCxx,
  testPresetEnv,
  useSeat,
} from './lib/cmake';
import {
  ctestArgs,
  ctestStep,
  E2E_CASES,
  E2E_TARGETS,
  e2eSelection,
  needTestedLabels,
  onlyBuilt,
} from './lib/ctest';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red, refuse, usage } from './lib/exit';
import { Git } from './lib/git';
import type { SlotOptions } from './lib/heavy';
import { Holds } from './lib/holds';
import { includers, isTooling, moduleOf } from './lib/includes';
import { clangTidy, TIDY_MAJOR } from './lib/llvm';
import { eachLine, Steps } from './lib/log';
import { pinnedTool } from './lib/pinned-tools';
import {
  e2eScope,
  FAST,
  isLinted,
  isNightly,
  parseShard,
  shardOf,
  targetsFor,
  tidyScope,
  tidyScopeKind,
  tidyWeight,
  withEntryPoints,
} from './lib/scope';
import { shardCount, splitCtest, UNIT_BINARY } from './lib/shards';
import {
  configureLine,
  isClang,
  jobs,
  needBun,
  needCxx,
  needTools,
  needVcpkg,
  waitingJobs,
} from './lib/toolchain';
import { isWeb } from './lib/web';
import { needWeb, webChanged, webScoped, webStage } from './lib/web-stage';
import { ciClang, gccMajor, installGcc, secondGcc, units } from './syntax';

export const STAGES = [
  'public-tree',
  'format',
  'scripts',
  'asan',
  'e2e',
  'tidy',
  'tsan',
  'bench',
  'web',
] as const;
export type Stage = (typeof STAGES)[number];

export const HELP = `Usage: bin/check [--only <stages>] [--skip <stages>]     the full gate
       bin/check <path>...                                   the scoped fast gate
       bin/check --syntax <path>...                          only: do GCC and Clang accept these files?

The full gate's stages, in order (<stages> is a comma list):
  public-tree  bin/check-public-tree --self-test, then the scan
  format       clang-format (CI's version, refused otherwise) --dry-run --Werror on every C++ file
  scripts      the bin/ tooling: bun install --frozen-lockfile, tsc --noEmit, biome, bun test
               scripts, shellcheck bin/ and ci/; the workflows, by actionlint and zizmor (CI's
               versions, refused otherwise); and the module dependency rule (bun scripts/deps.ts)
  asan         configure + build with ASan+UBSan (LSan on), -Werror, no PCH; run every test but
               the end-to-end suite
  e2e          the end-to-end suite (ctest e2e/...) on the asan build; alone, it builds only what
               the suite runs
  tidy         clang-tidy 22 (CI's major, refused otherwise) via bin/tidy over the asan compile
               database, scoped below
  tsan         build the TSan test binaries, run the tests labelled concurrency or e2e, but the
               long soak
  bench        bench/selftest and the eval harness unit tests, in slices side by side (no
               network, no model)
  web          web/'s own gate, x verify (web/CLAUDE.md), on its packages, a Postgres in a
               container (docker, or TEST_DATABASE_URL) and a Chrome, each refused when missing.
               Not asked for by name, it runs on main and when web/ differs from the base
  LOL_WEB_PART="<step>[,<step>...][ k/n]"   only these steps of it (CI runs three parts)

Tidy scope: on a branch (and a PR) the .cpp files changed against the base plus every .cpp
including a changed header, directly or through another header of ours; the same for a push to
main, against HEAD^1 (the merge); every file on main outside CI and in CI's nightly run;
everything when .clang-tidy, CMake, the presets, the vcpkg manifest or configuration, or a port
changed or was deleted.
  LOL_TIDY=all|changed      override the scope
  LOL_TIDY_SHARD=<k>/<n>    check only the k-th of n slices of it, of one weight (CI runs n legs)

Test shards: LOL_TEST_SHARDS=<n> runs the asan stage's unit tests as Catch2 shards of lol_tests side
by side, the [slow] cases first (n shards) and the others after (n more), and the rest (canaries,
corpora) through ctest; unset, every case is its own ctest process. A [nightly] case, the long form
of a random walk, runs in CI's nightly and in a run by hand only (here: bin/test -L nightly).

The tests' TMPDIR is a directory of this run's own, on /dev/shm when it is writable, runs programs
and has 2 GiB free, else in the system temp dir; the summary line says which. It is removed when
the run ends, red or green.

The scripts' tests, the evals' and those of what GCC built (asan, e2e) run as in a small container:
umask 077, and a parent that never waits for the dead it is given. The tests of what Clang built run
as on any machine. What of it cannot be made here (python3 is missing, or this is a Mac) the summary
says.

Several agents in one checkout share the build dir: a second run waits for the first, then compiles
only what changed since. LOL_SEAT=<name> builds apart, in build/<preset>@<name>, and logs under
tmp/lol/check@<name>/: for a run that nobody should wait for (a soak, other flags).

The scoped gate, for the files you touched: the public-tree scan, clang-format on those files, the
scripts stage when bin/, scripts/, ci/ or a workflow changed (for a document, .claude/ or .dz/ its
tests alone, which hold what those say), and for C++: the debug build; the touched files read
by a second GCC, the one here nearest to CI's 14, and by CI's Clang 19 with macOS's 64-bit types
(syntax and warnings, seconds; the summary says so when one is not here: scripts/syntax.ts); the
tests of every module those files, and those including a touched header, belong to (ctest label
<module> = the Catch2 tag; a module with no tagged test is red); and last, being the slowest,
clang-tidy on all of those. A prompts/ or skills/ change builds and runs every fast test (they are
compiled in); a tests/e2e/*_test.cpp builds lol_e2e_tests and runs that file's cases. A path under
web/: x verify's static steps over web/, then the unit tests the path reaches (x impact); no
container, no browser. A path neither in the tree nor deleted in git is bad usage (64). Passing
exits 79.

--syntax reads the .cpp and .hpp files you name with -fsyntax-only -Werror, on the flags of
build/debug: 10 s for one file, a minute for 30, no build, no queue and no lock, so it disturbs
nobody else's. It is the check for an agent in a checkout where another one builds. The compilers: the GCC build/debug is built
with, if it is one, the one nearest to CI's 14, and CI's Clang 19, which reads uint64_t and int64_t as
macOS has them (without it: said, not refused). What it cannot see: the linker, the tests, and
warnings that need the optimizer. A new file is read on the flags of the nearest one that is built;
one that has none is named, and the exit is 75. It needs one build of the debug preset before
(bin/test). Passing exits 79.

Output: one summary line with each step's time; on failure the error lines and the log path.
Full logs in tmp/lol/check/last/ (one dir per run; LOL_VERBOSE=1 streams them; CI always does).

Exit codes: 0 the full gate (or the stages selected) passes · 79 the scoped gate passed, CI
grades the rest · 64 bad usage (an unknown stage, a path that does not exist) · 75 a precondition is missing (a tool, vcpkg, a compiler): refused to grade ·
any other: red`;

const SCRIPT = 'bin/check';

/** The tags of the cases the tsan stage runs; its build takes the files that hold one
 * (cmake/test_part.cmake). */
export const TSAN_LABELS = 'concurrency|e2e';

/**
 * What the tsan stage runs, one ctest process per case (never sharded): every test tagged
 * [concurrency] and the end-to-end suite, but the [soak] case: one long run of steps the suite's
 * other cases take too (the short four-worker soak stays).
 */
const tsanLabels = (nightly: boolean): string[] => [
  '-L',
  TSAN_LABELS,
  '-LE',
  nightly ? '^soak$' : '^(soak|nightly)$',
];

/** ctest's words for "not the [nightly] cases". */
const NOT_NIGHTLY = ['-LE', '^nightly$'] as const;

export function stagesFrom(only: string | undefined, skip: string | undefined): Stage[] {
  const parse = (text: string | undefined): Stage[] => {
    if (text === undefined) return [];
    return text.split(',').map((s) => {
      if (!(STAGES as readonly string[]).includes(s))
        throw usage(`${SCRIPT}: unknown stage ${s} (stages: ${STAGES.join(',')})`);
      return s as Stage;
    });
  };
  const chosen = only === undefined ? [...STAGES] : parse(only);
  const skipped = parse(skip);
  return STAGES.filter((s) => chosen.includes(s) && !skipped.includes(s));
}

export interface Ctx {
  readonly root: string;
  readonly run: Runner;
  readonly steps: Steps;
  readonly git: Git;
  readonly env: Record<string, string | undefined>;
  /** The machine's queue; a test's fake. */
  readonly queue?: Partial<SlotOptions>;
}

/** Files git knows or would add, by pathspec. */
const listed = (c: Ctx, ...specs: string[]): Promise<string[]> =>
  c.git.lines(['ls-files', '--cached', '--others', '--exclude-standard', '--', ...specs]);

/**
 * clang-format over `files`, on every core: `xargs` ends 123 when one of its runs is red. One line a
 * file (`--ferror-limit`): the cure is the same for all of them, `clang-format -i`.
 */
async function formatStep(c: Ctx, files: readonly string[]): Promise<void> {
  const clangFormat = await pinnedTool(c.run, SCRIPT, 'clang-format', { env: c.env });
  const cores = String(jobs(c.env, availableParallelism()));
  await c.steps.step(
    'format',
    [
      'xargs',
      '-0',
      '-n',
      '32',
      '-P',
      cores,
      clangFormat,
      '--dry-run',
      '--Werror',
      '--ferror-limit=1',
    ],
    { cwd: c.root, input: files.join('\0') },
  );
}

/**
 * The workflows and the action: actionlint for syntax, expressions and their shell, zizmor for what
 * lets a stranger run code or read a secret. Offline: the verdict is this tree's, not that of what
 * an advisory database says today.
 */
async function workflowSteps(c: Ctx, actionlint: string, zizmor: string): Promise<void> {
  const files = await listed(c, '.github/workflows/*.yml', '.github/workflows/*.yaml');
  await c.steps.step('actionlint', [actionlint, ...files], { cwd: c.root });
  const more = await listed(c, '.github/dependabot.yml', 'action.yml');
  await c.steps.step(
    'zizmor',
    [zizmor, '--offline', '--no-progress', '--config', '.github/zizmor.yml', ...files, ...more],
    {
      cwd: c.root,
    },
  );
}

async function installStep(c: Ctx): Promise<void> {
  await c.steps.step('bun install', ['bun', 'install', '--frozen-lockfile'], { cwd: c.root });
}

async function scriptsTests(c: Ctx): Promise<void> {
  // The tests make build dirs of their own: this run's seat is not theirs.
  const env = { LOL_BUILD_SUFFIX: undefined };
  // Bun's own limit of 5 s a test is for a quiet machine: beside a build, one that starts a few
  // programs takes longer and is not red for it. One that hangs still ends.
  const tests = ['bun', 'test', '--parallel', '--timeout', '30000', 'scripts'];
  await c.steps.step('scripts tests', tests, { cwd: c.root, env, bareBox: true });
}

/** Documents, .claude/ and .dz/: the scripts' tests hold their sizes, links and facts. */
async function proseStage(c: Ctx): Promise<void> {
  needBun(SCRIPT);
  await installStep(c);
  await scriptsTests(c);
}

async function scriptsStage(c: Ctx): Promise<void> {
  needBun(SCRIPT);
  // Refused before the tests run, not after.
  const actionlint = await pinnedTool(c.run, SCRIPT, 'actionlint', { env: c.env });
  const zizmor = await pinnedTool(c.run, SCRIPT, 'zizmor', { env: c.env });
  await installStep(c);
  await c.steps.step('typecheck', ['bun', 'x', 'tsc', '--noEmit', '-p', 'tsconfig.json'], {
    cwd: c.root,
  });
  await c.steps.step('lint', ['bun', 'x', 'biome', 'ci', '--error-on-warnings', 'scripts'], {
    cwd: c.root,
  });
  await scriptsTests(c);
  await depsStep(c);
  await workflowSteps(c, actionlint, zizmor);
  if (Bun.which('shellcheck') === null) {
    if (c.env['GITHUB_ACTIONS'] !== undefined) throw refuse(`${SCRIPT}: shellcheck missing in CI`);
    c.steps.note('shellcheck: not installed here (CI runs it)');
    return;
  }
  const shell = await listed(c, 'bin/*', 'ci/*.sh');
  await c.steps.step('shellcheck', ['shellcheck', '-x', ...shell], { cwd: c.root });
}

/** The module dependency rule of docs/idea/12-architecture.md over src/lol/'s includes. */
async function depsStep(c: Ctx): Promise<void> {
  await c.steps.step('dependency rule', ['bun', 'scripts/deps.ts'], { cwd: c.root });
}

/**
 * Clang passes what only GCC flags (-Wshadow on locals, -Wdangling-reference,
 * -Wmaybe-uninitialized: three red CI runs a Clang box called green): the summary says so.
 */
export function clangNote(c: Ctx, cxx: string): void {
  if (isClang(cxx))
    c.steps.note(
      `built with ${cxx}: GCC-only warnings are graded by CI's gcc-14 leg (bin/ci gcc-14)`,
    );
}

const ctestJobs = (c: Ctx, count = jobs): string[] => [
  '-j',
  String(count(c.env, availableParallelism())),
];

/** The asan stage's tests, all but the end-to-end suite: one ctest entry per case, or with
 * LOL_TEST_SHARDS=<n> the unit cases as Catch2 shards and the rest through ctest
 * (scripts/lib/shards.ts). */
async function asanTests(
  c: Ctx,
  env: Readonly<Record<string, string>>,
  bareBox: boolean,
): Promise<void> {
  const n = shardCount(c.env['LOL_TEST_SHARDS']);
  const nightly = isNightly(c.env);
  const which = nightly ? [] : NOT_NIGHTLY;
  if (n === undefined) {
    await ctestStep(
      c.steps,
      c.run,
      c.root,
      'asan',
      'asan tests',
      ['ctest', '--preset', 'asan', ...ctestJobs(c), '-E', E2E_CASES, ...which, '--no-tests=error'],
      { cwd: c.root, env, heavy: true, bareBox },
    );
    return;
  }
  if (Number.isNaN(n))
    throw usage(`${SCRIPT}: bad LOL_TEST_SHARDS=${c.env['LOL_TEST_SHARDS']} (want a count)`);
  const shown = await c.run(['ctest', '--preset', 'asan', '--show-only=json-v1'], { cwd: c.root });
  if (shown.code !== 0) throw red(`${SCRIPT}: ctest --show-only failed: ${shown.stderr.trim()}`);
  const split = splitCtest(shown.stdout, nightly);
  if (split.binary === undefined) throw red(`${SCRIPT}: ctest lists no ${UNIT_BINARY} case`);
  await c.steps.step(
    'asan unit tests',
    [
      'bun',
      join(c.root, 'scripts/shard-run.ts'),
      String(n),
      split.binary,
      String(split.unitCases),
      String(split.slowCases),
      ...(nightly ? ['--nightly'] : []),
    ],
    // No per-case ctest timeout here: a hung case ends the step instead.
    {
      cwd: buildDir(c.root, 'asan'),
      env: { ...testPresetEnv(c.root, 'asan'), ...env },
      heavy: true,
      timeoutMs: 30 * 60_000,
      bareBox,
    },
  );
  if (split.others.length > 0)
    await ctestStep(
      c.steps,
      c.run,
      c.root,
      'asan',
      'asan other tests',
      ['ctest', '--preset', 'asan', ...ctestJobs(c), '-I', `0,0,0,${split.others.join(',')}`],
      { cwd: c.root, env, heavy: true, bareBox },
    );
}

/** `buildDirName`: bin/tidy's --preset is a directory under build/, a seat's included. */
async function runTidy(c: Ctx, buildDirName: string, files: readonly string[]): Promise<void> {
  const argv = ['bin/tidy', '--preset', buildDirName, ...files];
  const name = `clang-tidy ${TIDY_MAJOR}`;
  await c.steps.step(name, argv, { cwd: c.root, heavy: true });
  // How much of it came from the cache of clean results.
  let tally: string | undefined;
  await eachLine(c.steps.logFor(name) ?? '', (line) => {
    tally = /\b\d+ cached, \d+ tidied/.exec(line)?.[0] ?? tally;
  });
  if (tally !== undefined) c.steps.note(tally);
}

/** The files of the tidy scope that `preset` builds: the k-th of n slices of them. */
async function tidyFiles(
  c: Ctx,
  preset: string,
  [k, n]: readonly [number, number],
): Promise<string[]> {
  const ref =
    c.env['GITHUB_REF'] ??
    `refs/heads/${(await c.git.out(['rev-parse', '--abbrev-ref', 'HEAD'])).trim()}`;
  const scope = tidyScopeKind(c.env, ref);
  const base = await c.git.changeBase(c.env);
  const changed = base === undefined ? undefined : await c.git.changedFiles(base);
  const deleted = base === undefined ? [] : await c.git.deletedFiles(base);
  const sources = await c.git.sources();
  const files = tidyScope({ scope, changed, deleted, sources });
  const built = compiledFiles(c.root, preset);
  // A file the preset does not build is another preset's sanitizer canary.
  const mine = files.filter((f) => isLinted(f) && built.has(f));
  const weigh = (f: string): number => tidyWeight(f, sources.get(f)?.length ?? 0);
  return shardOf(new Map(mine.map((f) => [f, weigh(f)])), k, n);
}

export async function full(c: Ctx, stages: readonly Stage[]): Promise<number> {
  using holds = new Holds({ ...c, script: SCRIPT });
  const shardText = c.env['LOL_TIDY_SHARD'] ?? '1/1';
  const shard = parseShard(shardText);
  if (shard === undefined)
    throw usage(`${SCRIPT}: bad LOL_TIDY_SHARD=${shardText} (want k/n with 1 <= k <= n)`);
  const has = (s: Stage): boolean => stages.includes(s);
  const asanBuild = has('asan') || has('e2e') || has('tidy');
  const cxxStages = asanBuild || has('tsan');
  let cxx = { cxx: '', cc: '' };
  if (has('tidy')) await clangTidy(c.run, SCRIPT); // refuse before any build
  if (has('web')) await needWeb(c);
  if (cxxStages) {
    needTools(SCRIPT, ['cmake', 'ninja']);
    needVcpkg(SCRIPT);
    cxx = await needCxx(c.run, SCRIPT, c.env);
    clangNote(c, cxx.cxx);
    await c.steps.markCcache();
  }
  if (has('public-tree')) {
    await c.steps.step('public tree self-test', ['bin/check-public-tree', '--self-test'], {
      cwd: c.root,
    });
    await c.steps.step('public tree', ['bin/check-public-tree'], { cwd: c.root });
  }
  if (has('format')) await formatStep(c, await listed(c, '*.cpp', '*.hpp'));
  if (has('scripts')) await scriptsStage(c);
  // bench and web build nothing here, but their steps fill the machine: they take the run's slot too.
  if (cxxStages || has('bench') || has('web'))
    await holds.build(...(asanBuild ? ['asan'] : []), ...(has('tsan') ? ['tsan'] : []));
  if (asanBuild) await configure(c.steps, c.root, 'asan', cxx, true);
  // What GCC built is tested as in a small container, what Clang built as on any machine: CI runs
  // both on every change, so each condition is seen once and none costs a run of its own.
  const gcc = !isClang(cxx.cxx);
  const bareBox = gcc;
  if (has('asan')) {
    await build(c.steps, c.root, 'asan');
    await asanTests(c, await holds.testEnv(), bareBox);
  }
  if (has('e2e')) {
    if (!has('asan')) await build(c.steps, c.root, 'asan', E2E_TARGETS);
    const select = ctestArgs(['-R', E2E_CASES], E2E_TARGETS);
    await ctestStep(
      c.steps,
      c.run,
      c.root,
      'asan',
      'e2e tests',
      ['ctest', '--preset', 'asan', ...ctestJobs(c, waitingJobs), ...select],
      { cwd: c.root, env: await holds.testEnv(), heavy: true, bareBox },
    );
  }
  if (has('tidy')) {
    // Alone (a CI tidy leg), only the generated headers are needed, not the whole build.
    if (!has('asan'))
      await build(c.steps, c.root, 'asan', ['generated/lol/embedded.hpp'], {
        name: 'generated headers',
      });
    const files = await tidyFiles(c, 'asan', shard);
    if (files.length === 0) c.steps.note('clang-tidy: no C++ in scope');
    else await runTidy(c, buildName('asan'), files);
  }
  if (has('tsan')) {
    await configure(c.steps, c.root, 'tsan', cxx, true);
    // Only what these labels run: the unit tests, the real binary end to end, the race canary.
    await build(c.steps, c.root, 'tsan', ['lol_tests', 'lol_e2e_tests', 'lol_canary_race']);
    await ctestStep(
      c.steps,
      c.run,
      c.root,
      'tsan',
      'tsan tests',
      [
        'ctest',
        '--preset',
        'tsan',
        ...ctestJobs(c, waitingJobs),
        ...tsanLabels(isNightly(c.env)),
        '--no-tests=error',
      ],
      { cwd: c.root, env: await holds.testEnv(), heavy: true, fixedAddresses: gcc },
    );
  }
  if (has('bench')) {
    needTools(SCRIPT, ['python3']);
    // It compiles the harness, which a box's own c++ (GCC 13 on Ubuntu 24.04) is too old for.
    if (!cxxStages) cxx = await needCxx(c.run, SCRIPT, c.env);
    await c.steps.step('bench selftest', ['bench/selftest'], {
      cwd: c.root,
      env: { CXX: cxx.cxx },
      heavy: true,
    });
    await c.steps.step('eval harness', ['bun', 'scripts/eval-tests.ts'], {
      cwd: c.root,
      env: await holds.testEnv(),
      bareBox: true,
    });
  }
  if (has('web')) await webStage(c);
  const all = stages.length === STAGES.length;
  await c.steps.summary('green', all ? undefined : `stages: ${stages.join(' ')}`);
  return EXIT.ok;
}

/**
 * Exit 64 for a path that is not in the tree and was not deleted against the base (or HEAD when
 * there is none): a typo, or a path relative to another directory, would otherwise grade nothing
 * and pass.
 */
async function needPaths(c: Ctx, rel: readonly string[]): Promise<void> {
  const missing = rel.filter((p) => p.startsWith('..') || !existsSync(join(c.root, p)));
  if (missing.length === 0) return;
  const base = await c.git.changeBase(c.env);
  const deleted = new Set(base === undefined ? [] : await c.git.deletedFiles(base));
  for (const p of missing) {
    if (deleted.has(p)) continue;
    if (!p.startsWith('..') && (await c.git.ok(['cat-file', '-e', `HEAD:${p}`]))) continue;
    throw usage(
      `${SCRIPT}: no such file ${p} (not in the tree, not deleted in git): paths are relative to the current directory`,
    );
  }
}

/** The paths a run was given, from the root, and the C++ files among them that are there. */
async function named(c: Ctx, paths: readonly string[]): Promise<{ rel: string[]; cpp: string[] }> {
  const rel = paths.map((p) => relative(c.root, resolve(p)));
  await needPaths(c, rel);
  const cpp = rel.filter((p) => /\.[ch]pp$/.test(p) && existsSync(join(c.root, p)));
  return { rel, cpp };
}

const isProse = (path: string): boolean => /^(\.claude|\.dz|docs)\/|^[^/]*\.md$/.test(path);

export async function scoped(c: Ctx, paths: readonly string[]): Promise<number> {
  using holds = new Holds({ ...c, script: SCRIPT });
  const { rel, cpp } = await named(c, paths);
  const modules = [...new Set(rel.flatMap((p) => moduleOf(p) ?? []))].sort();
  await c.steps.step('public tree', ['bin/check-public-tree'], { cwd: c.root });
  if (cpp.length > 0) await formatStep(c, cpp);
  if (rel.some(isTooling)) await scriptsStage(c);
  else if (rel.some(isProse)) await proseStage(c);
  if (!rel.some(isTooling) && rel.some((p) => p.startsWith('src/lol/'))) await depsStep(c);
  let linted = 0;
  // Prompts and skills are compiled in (generated/lol/embedded.hpp): any test may read them.
  const embedded = rel.some((p) => /^(prompts|skills)\//.test(p));
  // needPaths proved a path that is gone was deleted in git.
  const there = (p: string): boolean => existsSync(join(c.root, p));
  const e2e = e2eScope(
    rel.filter(there),
    rel.filter((p) => !there(p)),
  );
  const cxxGate = cpp.length > 0 || modules.length > 0 || embedded || e2e.length > 0;
  if (cxxGate) {
    needTools(SCRIPT, ['cmake', 'ninja']);
    needVcpkg(SCRIPT);
    const cxx = await needCxx(c.run, SCRIPT, c.env, provenCxx(c.root, 'debug'));
    const second = await secondGcc(c.run, cxx.cxx);
    const readers = [second, ciClang()];
    for (const { note } of readers) if (note !== undefined) c.steps.note(note);
    await c.steps.markCcache();
    await holds.build('debug');
    await configure(c.steps, c.root, 'debug', cxx);
    const reached = includers(cpp, await c.git.sources()).filter(isLinted);
    // Only what is graded: the module tests live in lol_tests; prompts/skills run every fast test;
    // an e2e test file builds the e2e binary; an entry point the change reaches (src/main.cpp)
    // links its executable.
    const fastTargets = targetsFor(embedded ? FAST : ['-L'], false) ?? [];
    const targets = withEntryPoints(
      e2e.length > 0 ? [...fastTargets, 'lol_e2e_tests'] : fastTargets,
      reached,
    );
    await build(c.steps, c.root, 'debug', targets);
    const built = compiledFiles(c.root, 'debug');
    if (built.size === 0)
      throw refuse(
        `${SCRIPT}: no build/${buildName('debug')}/compile_commands.json, so nothing can be linted: reconfigure the debug preset`,
      );
    // A translation unit the debug build should compile but does not list is a broken compile
    // database, not "nothing to lint". Only the sanitizer canaries are absent by design.
    const absent = reached.filter((f) => !built.has(f) && !f.startsWith('tests/canary/'));
    if (absent.length > 0)
      throw refuse(
        `${SCRIPT}: build/${buildName('debug')}/compile_commands.json lacks ${absent.join(' ')}: ${configureLine(buildName('debug'))} --fresh`,
      );
    for (const { cxx: reader } of cpp.length > 0 ? readers : [])
      if (reader !== undefined)
        await c.steps.step(
          `${reader} syntax`,
          ['bun', 'scripts/syntax.ts', reader, buildDir(c.root, 'debug'), ...cpp],
          { cwd: c.root, heavy: true },
        );
    const lint = reached.filter((f) => built.has(f));
    linted = lint.length;
    // Test every module a linted translation unit belongs to, not only the touched files' own.
    for (const m of lint.flatMap((f) => moduleOf(f) ?? []))
      if (!modules.includes(m)) modules.push(m);
    modules.sort();
    const ctest = (select: readonly string[]): string[] => [
      'ctest',
      '--preset',
      'debug',
      ...ctestJobs(c),
      ...ctestArgs(select, targets),
    ];
    const heavyHere = { cwd: c.root, env: await holds.testEnv(), heavy: true };
    if (embedded) {
      await ctestStep(c.steps, c.run, c.root, 'debug', 'tests', ctest(FAST), heavyHere);
    } else if (modules.length > 0) {
      await needTestedLabels(c.run, c.root, 'debug', modules, SCRIPT, NOT_NIGHTLY);
      const select = ['-L', `^(${modules.join('|')})$`, ...NOT_NIGHTLY];
      await ctestStep(c.steps, c.run, c.root, 'debug', 'tests', ctest(select), heavyHere);
    }
    const filters = onlyBuilt(targets);
    const e2eSelect = await e2eSelection(c.run, c.root, 'debug', e2e, SCRIPT, filters);
    if (e2eSelect !== undefined)
      await ctestStep(c.steps, c.run, c.root, 'debug', 'e2e tests', ctest(e2eSelect), heavyHere);
    // Last: the tests say in seconds what is broken, a header's includers take minutes to lint.
    if (lint.length > 0) await runTidy(c, buildName('debug'), lint);
  }
  const web = rel.filter(isWeb);
  if (web.length > 0 && !cxxGate) await holds.build(); // the run's slot, taken above for C++
  if (web.length > 0) c.steps.note(`web/: ${await webScoped(c, web)}`);
  await c.steps.summary(
    'scoped gate passed',
    `${cpp.length} C++ file(s), ${linted} linted, modules: ${embedded ? 'all (prompts/skills changed)' : modules.join('|') || 'none'}${e2e === 'all' ? ', every e2e case' : e2e.length > 0 ? `, e2e: ${e2e.join(' ')}` : ''}; CI grades the rest`,
  );
  return EXIT.scoped;
}

/** bin/check --syntax: the named files alone, by every compiler whose word counts; builds and locks nothing. */
export async function syntaxOnly(c: Ctx, paths: readonly string[]): Promise<number> {
  const { cpp } = await named(c, paths);
  if (cpp.length === 0) throw usage(`${SCRIPT}: --syntax wants .cpp or .hpp files`);
  const dir = buildDir(c.root, 'debug');
  const built = provenCxx(c.root, 'debug');
  const db = compileEntries(c.root, dir);
  if (built === undefined || db === undefined)
    throw refuse(
      `${SCRIPT}: --syntax reads the flags of build/debug, and there is none: bin/test -R embed makes it`,
    );
  const second = await secondGcc(c.run, built);
  const clang = ciClang();
  for (const { note } of [second, clang]) if (note !== undefined) c.steps.note(note);
  const own = (await gccMajor(c.run, built)) === undefined ? [] : [built];
  const gccs = [...own, second.cxx].filter((cxx) => cxx !== undefined);
  if (gccs.length === 0) throw refuse(`${SCRIPT}: --syntax needs a GCC: ${installGcc()}`);
  const { units: known, skipped } = units(cpp, db, await c.git.sources());
  if (known.length > 0) {
    // Not through heavy: a slot is what the build it must not wait for holds.
    for (const cxx of clang.cxx === undefined ? gccs : [...gccs, clang.cxx])
      await c.steps.step(
        `${basename(cxx)} syntax`,
        ['bun', 'scripts/syntax.ts', cxx, dir, ...known.map((u) => u.file)],
        { cwd: c.root },
      );
    await c.steps.summary('syntax passes', `${known.length} C++ file(s); no build, no tests`);
  }
  if (skipped.length > 0)
    throw refuse(
      `${SCRIPT}: not read: ${skipped.join(' ')}: build/debug compiles nothing in that top directory, so no flags are known`,
    );
  return EXIT.scoped;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['syntax']);
    onlyFlags(args, ['only', 'skip', 'syntax']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const syntax = flagBool(args, 'syntax');
    if (
      (syntax || args.positional.length > 0) &&
      (args.flags.has('only') || args.flags.has('skip'))
    )
      throw usage(`${SCRIPT}: ${syntax ? '--syntax' : 'paths'} and --only/--skip do not mix`);
    const root = join(import.meta.dir, '..');
    needTools(SCRIPT, ['git']);
    const seat = useSeat(SCRIPT);
    const c: Ctx = {
      root,
      run,
      steps: new Steps({ script: `${SCRIPT}${seat}`, root, run }),
      git: new Git(run, root),
      env: process.env,
    };
    if (syntax) return syntaxOnly(c, args.positional);
    if (args.positional.length > 0) return scoped(c, args.positional);
    const only = flagString(args, 'only');
    const stages = stagesFrom(only, flagString(args, 'skip'));
    if (only !== undefined || !stages.includes('web') || (await webChanged(c.git, c.env)))
      return full(c, stages);
    c.steps.note('web/ as on origin/main: not graded (--only web)');
    return full(
      c,
      stages.filter((s) => s !== 'web'),
    );
  });
}
