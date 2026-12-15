// bin/integrate [<branch>|<PR number>...]: do these branches build and pass together? Catches
// cross-slice drift (each PR green alone, red merged) before it lands.

import { existsSync, mkdirSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red } from './lib/exit';
import { Git } from './lib/git';
import { heavyWrap } from './lib/heavy';
import { Digest } from './lib/log';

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
Builds queue through heavy on a shared box. Full logs: tmp/lol/integrate/.

Env:  LOL_INTEGRATE_BUILD  build command, run with bash in the worktree after each merge
      LOL_INTEGRATE_TEST   test command at the end (default: bin/test)

Exit codes: 0 every target merged, built and passed · 1 a conflict, compile error or test
            failure · 75 git, gh (for the default list) or bun is missing`;

const DEFAULT_BUILD =
  '{ [[ -f build/debug/build.ninja ]] || cmake --preset debug --log-level=WARNING; } && cmake --build --preset debug -- -k 0';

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

async function digest(path: string): Promise<string[]> {
  const d = new Digest();
  for (const l of (await Bun.file(path).text()).split('\n')) d.push(l);
  return d.lines();
}

export async function integrate(o: IntegrateOptions): Promise<number> {
  const logs = join(o.root, 'tmp', 'lol', 'integrate');
  rmSync(logs, { recursive: true, force: true });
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
    });

  await main.out(['fetch', '--quiet', 'origin', 'main']);
  await main.out(['worktree', 'add', '--quiet', '-b', branch, tree, 'origin/main']);
  try {
    const git = new Git(
      (argv, opts = {}) => o.run(argv, { ...opts, env: { ...env, ...opts.env } }),
      tree,
    );
    if ((await sh(o.build, 'main.log')).code !== 0) {
      o.write('bin/integrate: origin/main itself does not build; fix that first:\n');
      for (const l of await digest(join(logs, 'main.log'))) o.write(`  ${l}\n`);
      return EXIT.red;
    }
    const report: string[] = [];
    let merged = 0;
    let failed = false;
    for (const target of o.targets) {
      if (o.signal?.aborted === true) {
        o.write('bin/integrate: interrupted; cleaning up\n');
        return 130;
      }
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
      if ((await sh(o.build, `${slug}.log`)).code !== 0) {
        report.push(
          `${label}: COMPILE ERROR once merged (backed out; log tmp/lol/integrate/${slug}.log)`,
        );
        for (const l of await digest(join(logs, `${slug}.log`))) report.push(`    ${l}`);
        await git.out(['reset', '--quiet', '--hard', before]);
        failed = true;
        continue;
      }
      report.push(`${label}: merged and built (${sha.slice(0, 9)})`);
      merged += 1;
    }
    let tests = 'no target merged, so no tests ran';
    if (merged > 0) {
      const result = await sh(o.test, 'test.log');
      const text = await Bun.file(join(logs, 'test.log')).text();
      if (result.code === 0) {
        const passed = /\d+% tests passed.*/.exec(text)?.[0] ?? '';
        tests = `tests pass on all ${merged} merged target(s): ${passed}`;
      } else {
        failed = true;
        const list =
          text
            .split('The following tests FAILED:')[1]
            ?.split('\n')
            .filter((l) => /^\s+\d+ - /.test(l)) ?? [];
        const why =
          list.length > 0 ? list.map((l) => l.trim()) : await digest(join(logs, 'test.log'));
        tests = [
          `TESTS FAIL on the ${merged} merged target(s) (logs tmp/lol/integrate/test.log and test-run/):`,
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
    // The worktree, its branch and its build go on every exit, red or green.
    if (
      (await o.run(['git', 'worktree', 'remove', '--force', tree], { cwd: o.root })).code !== 0 &&
      existsSync(tree)
    ) {
      rmSync(tree, { recursive: true, force: true });
    }
    await o.run(['git', 'worktree', 'prune'], { cwd: o.root });
    await o.run(['git', 'branch', '-D', branch], { cwd: o.root });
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
    const root = join(import.meta.dir, '..');
    const targets = args.positional.length > 0 ? args.positional : await openPrs(run, root);
    if (targets.length === 0) {
      process.stdout.write('bin/integrate: no open pull requests, nothing to integrate\n');
      return EXIT.ok;
    }
    // Ctrl-C or kill: stop merging; the worktree and branch still go (integrate's finally).
    const abort = new AbortController();
    process.on('SIGINT', () => abort.abort());
    process.on('SIGTERM', () => abort.abort());
    const code = await integrate({
      root,
      targets,
      run,
      build: process.env['LOL_INTEGRATE_BUILD'] ?? DEFAULT_BUILD,
      test: process.env['LOL_INTEGRATE_TEST'] ?? 'bin/test',
      env: process.env,
      write: (t) => process.stdout.write(t),
      // Unique per run: a reused pid never names a worktree a killed run left behind.
      id: `${process.pid}-${crypto.randomUUID().slice(0, 8)}`,
      signal: abort.signal,
    });
    return code;
  });
}
