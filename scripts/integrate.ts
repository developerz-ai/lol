// bin/integrate [<branch>|<PR number>...]: do these branches build and pass together? Catches
// cross-slice drift (each PR green alone, red merged) before it lands.

import { existsSync, lstatSync, mkdirSync, readdirSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red, shutdown } from './lib/exit';
import { needGh } from './lib/gh';
import { Git } from './lib/git';
import { heavyWrap } from './lib/heavy';
import { ctestResult, digestFile, pruneRuns, runName } from './lib/log';
import { needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/integrate [<branch>|<PR number>...]
  (none)      every open PR from this repository's own branches, oldest first; a fork's PR runs
              its build and tests here with your access, so it is included only when named
  <branch>    a branch on origin, e.g. feat/net
  <N>         PR #N's head (refs/pull/N/head)

In a throwaway worktree (.claude/worktrees/integrate-<pid>-<random>, on a throwaway branch from
origin/main) it builds main, then merges each target in order and rebuilds after each merge:
  conflict       the merge is aborted; the conflicting files are listed
  compile error  the merge that broke the build is named with every failing file and diagnostic,
                 and backed out, so the targets after it are still graded
then runs bin/test on everything that merged. The worktree and branch are removed on any exit.
Builds queue through heavy on a shared box. Full logs: tmp/lol/integrate/<run>/.

Env:  LOL_INTEGRATE_BUILD  build command, run with bash in the worktree after each merge
      LOL_INTEGRATE_TEST   test command at the end (default: bin/test)

Exit codes: 0 every target merged, built and passed · 1 a conflict, compile error or test
            failure · 75 git, gh (for the default list), bun or what the build needs is missing`;

// Configured on every build: a merged PR may change a preset's cache variables or CMake itself.
const DEFAULT_BUILD =
  'cmake --preset debug --log-level=WARNING && cmake --build --preset debug -- -k 0';

/**
 * What builds the worktree, with what it needs in `env`: without VCPKG_ROOT or a compiler CMake
 * failed, and the verdict was that origin/main does not build. A missing one is refused (75).
 */
export async function buildCommand(
  runner: Runner,
  env: Record<string, string | undefined>,
): Promise<string> {
  const own = env['LOL_INTEGRATE_BUILD'];
  if (own !== undefined) return own;
  needTools('bin/integrate', ['cmake', 'ninja']);
  needVcpkg('bin/integrate', env);
  const { cxx, cc } = await needCxx(runner, 'bin/integrate', env);
  env['CXX'] = cxx;
  env['CC'] = cc;
  return DEFAULT_BUILD;
}

const IDENTITY = {
  GIT_AUTHOR_NAME: 'bin-integrate',
  GIT_AUTHOR_EMAIL: 'noreply@example.com',
  GIT_COMMITTER_NAME: 'bin-integrate',
  GIT_COMMITTER_EMAIL: 'noreply@example.com',
};

export interface IntegrateOptions {
  readonly root: string;
  readonly targets: readonly string[];
  readonly run: Runner;
  readonly build: string;
  readonly test: string;
  readonly env: Readonly<Record<string, string | undefined>>;
  readonly write: (text: string) => void;
  readonly id: string;
  /** Aborted by Ctrl-C or kill: stop merging, still clean up. */
  readonly signal?: AbortSignal;
}

/** Same-repository open PRs, oldest first. A failed query is an error, never "none open". */
export async function openPrs(runner: Runner, root: string): Promise<string[]> {
  const result = await runner(
    // gh pages internally; the limit is far above any open PR count, so the fork filter sees all.
    [
      'gh',
      'pr',
      'list',
      '--state',
      'open',
      '--limit',
      '1000',
      '--json',
      'number,isCrossRepository',
    ],
    {
      cwd: root,
    },
  );
  if (result.code !== 0)
    throw red(
      `bin/integrate: gh pr list failed: cannot tell which PRs are open\n${result.stderr.trim()}`,
    );
  const prs = JSON.parse(result.stdout) as { number: number; isCrossRepository: boolean }[];
  return prs
    .filter((p) => !p.isCrossRepository)
    .map((p) => p.number)
    .sort((a, b) => a - b)
    .map(String);
}

/**
 * Deletes build/<preset>/CMakeCache.txt inside `tree` only: a build or preset dir that is a
 * symlink (to a shared build) is never followed.
 */
export function clearCaches(tree: string): void {
  const build = join(tree, 'build');
  if (!existsSync(build) || lstatSync(build).isSymbolicLink()) return;
  for (const entry of readdirSync(build, { withFileTypes: true })) {
    if (!entry.isDirectory()) continue; // a symlink's Dirent is not a directory
    const cache = join(build, entry.name, 'CMakeCache.txt');
    if (existsSync(cache) && lstatSync(cache).isFile()) rmSync(cache, { force: true });
  }
}

export async function integrate(o: IntegrateOptions): Promise<number> {
  // Per run: a second integration from this checkout never touches this run's logs.
  const rel = join('tmp', 'lol', 'integrate', o.id);
  const logs = join(o.root, rel);
  pruneRuns(join(o.root, 'tmp', 'lol', 'integrate')); // runs older than a day
  mkdirSync(logs, { recursive: true });
  const tree = join(o.root, '.claude', 'worktrees', `integrate-${o.id}`);
  const branch = `integrate-${o.id}`;
  const main = new Git(o.run, o.root);
  const env = { ...IDENTITY };
  // bin/test inside the worktree writes its own logs under LOL_LOGS: here, so they outlive it.
  const sh = (command: string, log: string) =>
    o.run(heavyWrap(['bash', '-c', command], o.env), {
      cwd: tree,
      env: { ...env, LOL_LOGS: join(logs, 'test-run') },
      logFile: join(logs, log),
      ...(o.signal === undefined ? {} : { signal: o.signal }),
    });
  const interrupted = (): boolean => {
    if (o.signal?.aborted !== true) return false;
    o.write('bin/integrate: interrupted; cleaning up\n');
    return true;
  };

  await main.out(['fetch', '--quiet', 'origin', 'main']);
  // Its registration (.git/worktrees/<name>): removed by hand only if `worktree remove` fails.
  let admin = '';
  // Created inside the cleanup scope: a failing hook after a partial `worktree add`, or an
  // interrupt, still removes what exists (the name is this run's own, never someone else's).
  try {
    await main.out(['worktree', 'add', '--quiet', '-b', branch, tree, 'origin/main']);
    admin = (await new Git(o.run, tree).out(['rev-parse', '--absolute-git-dir'])).trim();
    const git = new Git(
      (argv, opts = {}) => o.run(argv, { ...opts, env: { ...env, ...opts.env } }),
      tree,
    );
    const base = await sh(o.build, 'main.log');
    if (interrupted()) return 130;
    if (base.code !== 0) {
      o.write('bin/integrate: origin/main itself does not build; fix that first:\n');
      for (const l of await digestFile(join(logs, 'main.log'))) o.write(`  ${l}\n`);
      return EXIT.red;
    }
    const report: string[] = [];
    let merged = 0;
    let failed = false;
    for (const target of o.targets) {
      if (interrupted()) return 130;
      const number = /^#?(\d+)$/.exec(target)?.[1];
      const label = number === undefined ? target : `#${number}`;
      const ref = number === undefined ? target : `pull/${number}/head`;
      const slug = label.replace(/[^A-Za-z0-9._-]/g, '_');
      if (!(await git.ok(['fetch', '--quiet', 'origin', ref]))) {
        report.push(`${label}: not found on origin (${ref})`);
        failed = true;
        continue;
      }
      const sha = (await git.out(['rev-parse', 'FETCH_HEAD'])).trim();
      // Back out to exactly here on a red build: a target already merged makes no merge commit,
      // so HEAD^ would drop the previous good one.
      const before = (await git.out(['rev-parse', 'HEAD'])).trim();
      if (
        !(await git.ok([
          'merge',
          '--quiet',
          '--no-ff',
          '--no-edit',
          '-m',
          `integrate ${label}`,
          sha,
        ]))
      ) {
        const files = await git.lines(['diff', '--name-only', '--diff-filter=U']);
        await git.out(['merge', '--abort']);
        report.push(`${label}: CONFLICT in ${files.join(' ') || '(see the merge output)'}`);
        failed = true;
        continue;
      }
      const built = await sh(o.build, `${slug}.log`);
      if (interrupted()) return 130;
      if (built.code !== 0) {
        report.push(`${label}: COMPILE ERROR once merged (backed out; log ${rel}/${slug}.log)`);
        for (const l of await digestFile(join(logs, `${slug}.log`))) report.push(`    ${l}`);
        await git.out(['reset', '--quiet', '--hard', before]);
        // Anything the rejected merge generated outside the build dir goes too (ninja tracks the
        // build dir's own outputs against the restored sources).
        await git.out(['clean', '-ffdxq', '-e', '/build/']);
        // Its cache variables too (a preset flag the rejected merge set): the next build
        // configures from the restored presets, and ccache keeps the objects.
        clearCaches(tree);
        failed = true;
        continue;
      }
      report.push(`${label}: merged and built (${sha.slice(0, 9)})`);
      merged += 1;
    }
    let tests = 'no target merged, so no tests ran';
    if (merged > 0) {
      const result = await sh(o.test, 'test.log');
      // A kill during the tests is never a green verdict, whatever the tests said.
      if (interrupted()) return 130;
      const { passed, failed: list } = await ctestResult(join(logs, 'test.log'));
      if (result.code === 0) {
        tests = `tests pass on all ${merged} merged target(s): ${passed}`;
      } else {
        failed = true;
        const why = list.length > 0 ? list : await digestFile(join(logs, 'test.log'));
        tests = [
          `TESTS FAIL on the ${merged} merged target(s) (logs ${rel}/test.log and test-run/):`,
          ...why.map((l) => `    ${l}`),
        ].join('\n');
      }
    }
    o.write(`bin/integrate: origin/main + ${o.targets.length} target(s), in order:\n`);
    for (const l of report) o.write(`  ${l}\n`);
    o.write(`  ${tests}\n`);
    o.write(failed ? 'bin/integrate: red\n' : 'bin/integrate: green\n');
    return failed ? EXIT.red : EXIT.ok;
  } finally {
    // The worktree, its branch and its build go on every exit, red or green, Ctrl-C included:
    // these commands outlive the shutdown signal, each bounded, and a failure is reported.
    const tidy = (argv: string[]) =>
      o.run(argv, { cwd: o.root, survivesShutdown: true, timeoutMs: 120_000 });
    const failed: string[] = [];
    // Only this run's worktree: never a global `git worktree prune`, which would also forget
    // someone else's missing detached worktree and its commits.
    if ((await tidy(['git', 'worktree', 'remove', '--force', tree])).code !== 0) {
      if (existsSync(tree)) rmSync(tree, { recursive: true, force: true });
      if (admin !== '' && existsSync(admin)) rmSync(admin, { recursive: true, force: true });
    }
    if ((await tidy(['git', 'branch', '-D', branch])).code !== 0)
      failed.push(`git branch -D ${branch}`);
    if (failed.length > 0)
      o.write(`bin/integrate: cleanup incomplete, run: ${failed.join('; ')}\n`);
  }
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    // PR numbers (or none given: every open PR) are read through gh; branch names are not.
    if (args.positional.length === 0 || args.positional.some((t) => /^#?\d+$/.test(t)))
      needGh('bin/integrate');
    const root = join(import.meta.dir, '..');
    const targets = args.positional.length > 0 ? args.positional : await openPrs(run, root);
    if (targets.length === 0) {
      process.stdout.write('bin/integrate: no open pull requests, nothing to integrate\n');
      return EXIT.ok;
    }
    const build = await buildCommand(run, process.env);
    const code = await integrate({
      root,
      targets,
      run,
      build,
      test: process.env['LOL_INTEGRATE_TEST'] ?? 'bin/test',
      env: process.env,
      write: (t) => process.stdout.write(t),
      // Unique per run: a reused pid never names a worktree a killed run left behind.
      id: runName(),
      // Ctrl-C or kill: the running command dies, nothing more merges, the finally cleans up.
      signal: shutdown.signal,
    });
    return code;
  });
}
