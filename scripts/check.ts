// bin/check: the gate. CI runs exactly this, split into legs by stage (bin/ci <leg> reproduces
// one locally). Heavy steps queue through `heavy` on a shared box by themselves.

import { existsSync } from 'node:fs';
import { join, relative, resolve } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { build, compiledFiles, configure } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { EXIT, main, refuse, usage } from './lib/exit';
import { Git } from './lib/git';
import { includers, isTooling, moduleOf } from './lib/includes';
import { LLVM_MAJOR, llvmTool } from './lib/llvm';
import { Steps } from './lib/log';
import { parseShard, shardOf, tidyScope } from './lib/scope';
import { needCxx, needTools, needVcpkg } from './lib/toolchain';

export const STAGES = [
  'public-tree',
  'format',
  'scripts',
  'asan',
  'tidy',
  'tsan',
  'bench',
] as const;
export type Stage = (typeof STAGES)[number];

export const HELP = `Usage: bin/check [--only <stages>] [--skip <stages>]     the full gate
       bin/check <path>...                                   the scoped fast gate

The full gate's stages, in order (<stages> is a comma list):
  public-tree  bin/check-public-tree --self-test, then the scan
  format       clang-format 19 (CI's major, refused otherwise) --dry-run --Werror on every C++ file
  scripts      the bin/ tooling: bun install --frozen-lockfile, tsc --noEmit, biome, bun test
               scripts, shellcheck bin/, plus the site gates CI runs (bun test site and an
               offline bun site/build.ts)
  asan         configure + build with ASan+UBSan (LSan on), -Werror, no PCH; run every test
  tidy         clang-tidy 19 (CI's major, refused otherwise) via bin/tidy over the asan compile
               database, scoped below
  tsan         build the TSan test binaries, run the tests labelled concurrency or e2e
  bench        bench/selftest and the eval harness unit tests (no network, no model)

Tidy scope (the same locally and in CI): every file on main; on a branch the .cpp files changed
against the base plus every .cpp including a changed header, directly or through another header of
ours; everything when .clang-tidy, CMake, the presets, the vcpkg manifest or configuration, or a
port changed or was deleted.
  LOL_TIDY=all|changed      override the scope
  LOL_TIDY_SHARD=<k>/<n>    check only the k-th of n slices of it (CI runs n legs)

The scoped gate, for the files you touched: the public-tree scan, clang-format on those files, the
scripts stage when bin/ or scripts/ changed, and for C++: the debug build, clang-tidy on the touched
.cpp files and those including a touched header, and the tests of every module those files belong to
(ctest label <module> = the Catch2 tag); a prompts/ or skills/ change builds and runs every fast
test (they are compiled in). Passing exits 79.

Output: one summary line with each step's time; on failure the error lines and the log path.
Full logs in tmp/lol/check/last/ (one dir per run; LOL_VERBOSE=1 streams them; CI always does).

Exit codes: 0 the full gate (or the stages selected) passes · 79 the scoped gate passed, CI
grades the rest · 75 a precondition is missing (a tool, vcpkg, a compiler): refused to grade ·
any other: red`;

const SCRIPT = 'bin/check';

function stagesFrom(only: string | undefined, skip: string | undefined): Stage[] {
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

interface Ctx {
  readonly root: string;
  readonly run: Runner;
  readonly steps: Steps;
  readonly git: Git;
  readonly env: Readonly<Record<string, string | undefined>>;
}

async function scriptsStage(c: Ctx): Promise<void> {
  needTools(SCRIPT, ['bun']);
  await c.steps.step('bun install', ['bun', 'install', '--frozen-lockfile'], { cwd: c.root });
  await c.steps.step('typecheck', ['bun', 'x', 'tsc', '--noEmit', '-p', 'tsconfig.json'], {
    cwd: c.root,
  });
  await c.steps.step('lint', ['bun', 'x', 'biome', 'ci', '--error-on-warnings', 'scripts'], {
    cwd: c.root,
  });
  await c.steps.step('scripts tests', ['bun', 'test', 'scripts'], { cwd: c.root });
  // pages.yml runs these two directly; --offline keeps the build hermetic (site/dist is
  // gitignored), so bin/check covers the same gates without a network call or a new stage.
  await c.steps.step('site tests', ['bun', 'test', 'site'], { cwd: c.root });
  await c.steps.step('site build', ['bun', 'site/build.ts', '--offline'], { cwd: c.root });
  if (Bun.which('shellcheck') === null) {
    if (c.env['GITHUB_ACTIONS'] !== undefined) throw refuse(`${SCRIPT}: shellcheck missing in CI`);
    c.steps.note('shellcheck: not installed here (CI runs it)');
    return;
  }
  const listed = ['ls-files', '--cached', '--others', '--exclude-standard', '--', 'bin/*'];
  const shell = await c.git.lines(listed);
  await c.steps.step('shellcheck', ['shellcheck', '-x', ...shell], { cwd: c.root });
}

async function runTidy(c: Ctx, preset: string, files: readonly string[]): Promise<void> {
  await c.steps.step(`clang-tidy ${LLVM_MAJOR}`, ['bin/tidy', '--preset', preset, ...files], {
    cwd: c.root,
    heavy: true,
  });
}

async function tidyFiles(c: Ctx, preset: string): Promise<string[]> {
  const scopeEnv = c.env['LOL_TIDY'];
  const ref =
    c.env['GITHUB_REF'] ??
    `refs/heads/${(await c.git.out(['rev-parse', '--abbrev-ref', 'HEAD'])).trim()}`;
  const scope =
    scopeEnv === 'all' || scopeEnv === 'changed'
      ? scopeEnv
      : ref === 'refs/heads/main'
        ? 'all'
        : 'changed';
  const base = await c.git.changeBase(c.env);
  const changed = base === undefined ? undefined : await c.git.changedFiles(base);
  const deleted = base === undefined ? [] : await c.git.deletedFiles(base);
  const files = tidyScope({ scope, changed, deleted, sources: await c.git.sources() });
  const built = compiledFiles(c.root, preset);
  // boost_impl.cpp only compiles Boost's own implementation; a file the preset does not build is
  // another preset's sanitizer canary.
  return files.filter((f) => f !== 'src/boost_impl.cpp' && built.has(f));
}

export async function full(c: Ctx, stages: readonly Stage[]): Promise<number> {
  const shardText = c.env['LOL_TIDY_SHARD'] ?? '1/1';
  const shard = parseShard(shardText);
  if (shard === undefined)
    throw usage(`${SCRIPT}: bad LOL_TIDY_SHARD=${shardText} (want k/n with 1 <= k <= n)`);
  const has = (s: Stage): boolean => stages.includes(s);
  const cxxStages = has('asan') || has('tidy') || has('tsan');
  let cxx = { cxx: '', cc: '' };
  if (has('tidy')) await llvmTool(c.run, SCRIPT, 'clang-tidy'); // refuse before any build
  if (cxxStages) {
    needTools(SCRIPT, ['cmake', 'ninja']);
    needVcpkg(SCRIPT);
    cxx = await needCxx(c.run, SCRIPT, c.env);
    await c.steps.markCcache();
  }
  if (has('public-tree')) {
    await c.steps.step('public tree self-test', ['bin/check-public-tree', '--self-test'], {
      cwd: c.root,
    });
    await c.steps.step('public tree', ['bin/check-public-tree'], { cwd: c.root });
  }
  if (has('format')) {
    const clangFormat = await llvmTool(c.run, SCRIPT, 'clang-format');
    const sources = await c.git.lines([
      'ls-files',
      '--cached',
      '--others',
      '--exclude-standard',
      '--',
      '*.cpp',
      '*.hpp',
    ]);
    await c.steps.step('format', [clangFormat, '--dry-run', '--Werror', ...sources], {
      cwd: c.root,
    });
  }
  if (has('scripts')) await scriptsStage(c);
  if (has('asan') || has('tidy')) await configure(c.steps, c.root, 'asan', cxx, true);
  if (has('asan')) {
    await build(c.steps, c.root, 'asan');
    await c.steps.step('asan tests', ['ctest', '--preset', 'asan'], { cwd: c.root, heavy: true });
  }
  if (has('tidy')) {
    // Alone (a CI tidy leg), only the generated headers are needed, not the whole build.
    if (!has('asan'))
      await build(c.steps, c.root, 'asan', ['generated/lol/embedded.hpp'], 'generated headers');
    const files = shardOf(await tidyFiles(c, 'asan'), shard[0], shard[1]);
    if (files.length === 0) c.steps.note('clang-tidy: no C++ in scope');
    else await runTidy(c, 'asan', files);
  }
  if (has('tsan')) {
    await configure(c.steps, c.root, 'tsan', cxx, true);
    // Only what these labels run: the unit tests, the real binary end to end, the race canary.
    await build(c.steps, c.root, 'tsan', ['lol_tests', 'lol_e2e_tests', 'lol_canary_race']);
    await c.steps.step(
      'tsan tests',
      ['ctest', '--preset', 'tsan', '-L', 'concurrency|e2e', '--no-tests=error'],
      {
        cwd: c.root,
        heavy: true,
      },
    );
  }
  if (has('bench')) {
    needTools(SCRIPT, ['python3']);
    await c.steps.step('bench selftest', ['bench/selftest'], { cwd: c.root, heavy: true });
    await c.steps.step(
      'eval harness',
      ['python3', '-m', 'unittest', 'discover', '-s', 'evals/tests'],
      { cwd: c.root },
    );
  }
  const all = stages.length === STAGES.length;
  await c.steps.summary('green', all ? undefined : `stages: ${stages.join(' ')}`);
  return EXIT.ok;
}

async function scoped(c: Ctx, paths: readonly string[]): Promise<number> {
  const rel = paths.map((p) => relative(c.root, resolve(p)));
  const cpp = rel.filter((p) => /\.[ch]pp$/.test(p) && existsSync(join(c.root, p)));
  const modules = [...new Set(rel.flatMap((p) => moduleOf(p) ?? []))].sort();
  await c.steps.step('public tree', ['bin/check-public-tree'], { cwd: c.root });
  if (cpp.length > 0) {
    const clangFormat = await llvmTool(c.run, SCRIPT, 'clang-format');
    await c.steps.step('format', [clangFormat, '--dry-run', '--Werror', ...cpp], {
      cwd: c.root,
    });
  }
  if (rel.some((p) => isTooling(p) || p.startsWith('site/'))) await scriptsStage(c);
  let linted = 0;
  // Prompts and skills are compiled in (generated/lol/embedded.hpp): any test may read them.
  const embedded = rel.some((p) => /^(prompts|skills)\//.test(p));
  if (cpp.length > 0 || modules.length > 0 || embedded) {
    needTools(SCRIPT, ['cmake', 'ninja']);
    needVcpkg(SCRIPT);
    const cxx = await needCxx(c.run, SCRIPT, c.env);
    await c.steps.markCcache();
    await configure(c.steps, c.root, 'debug', cxx);
    await build(c.steps, c.root, 'debug');
    const built = compiledFiles(c.root, 'debug');
    if (built.size === 0)
      throw refuse(
        `${SCRIPT}: no build/debug/compile_commands.json, so nothing can be linted: reconfigure the debug preset`,
      );
    const reached = includers(cpp, await c.git.sources()).filter(
      (f) => f !== 'src/boost_impl.cpp' && f.endsWith('.cpp'),
    );
    // A translation unit the debug build should compile but does not list is a broken compile
    // database, not "nothing to lint". Only the sanitizer canaries are absent by design.
    const absent = reached.filter((f) => !built.has(f) && !f.startsWith('tests/canary/'));
    if (absent.length > 0)
      throw refuse(
        `${SCRIPT}: build/debug/compile_commands.json lacks ${absent.join(' ')}: reconfigure (cmake --preset debug --fresh)`,
      );
    const lint = reached.filter((f) => built.has(f));
    linted = lint.length;
    if (lint.length > 0) await runTidy(c, 'debug', lint);
    // Test every module a linted translation unit belongs to, not only the touched files' own.
    for (const m of lint.flatMap((f) => moduleOf(f) ?? []))
      if (!modules.includes(m)) modules.push(m);
    modules.sort();
    if (modules.length > 0 || embedded) {
      const select = embedded ? ['-LE', 'slow|e2e'] : ['-L', `^(${modules.join('|')})$`];
      await c.steps.step('tests', ['ctest', '--preset', 'debug', ...select, '--no-tests=ignore'], {
        cwd: c.root,
        heavy: true,
      });
    }
  }
  await c.steps.summary(
    'scoped gate passed',
    `${cpp.length} C++ file(s), ${linted} linted, modules: ${embedded ? 'all (prompts/skills changed)' : modules.join('|') || 'none'}; CI grades the rest`,
  );
  return EXIT.scoped;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, ['only', 'skip']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    needTools(SCRIPT, ['git']);
    const c: Ctx = {
      root,
      run,
      steps: new Steps({ script: SCRIPT, root, run }),
      git: new Git(run, root),
      env: process.env,
    };
    if (args.positional.length > 0) {
      if (args.flags.has('only') || args.flags.has('skip'))
        throw usage(`${SCRIPT}: paths and --only/--skip do not mix`);
      return scoped(c, args.positional);
    }
    return full(c, stagesFrom(flagString(args, 'only'), flagString(args, 'skip')));
  });
}
