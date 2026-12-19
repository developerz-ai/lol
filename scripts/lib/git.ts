// git, through a Runner: what changed, the base it changed against, worktrees, and the sources
// the include graph reads.

import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import type { Runner } from './exec';
import { ScriptExit } from './exit';

export interface Worktree {
  readonly path: string;
  /** undefined for a detached HEAD. */
  readonly branch: string | undefined;
  /** The commit checked out (undefined for an unborn branch). */
  readonly head?: string | undefined;
  /** Its directory is gone: `git worktree prune` would drop the registration. */
  readonly prunable?: boolean;
}

/** `git worktree list --porcelain`, parsed. */
export function parseWorktrees(porcelain: string): Worktree[] {
  const trees: Worktree[] = [];
  for (const block of porcelain.split(/\n\n+/)) {
    const path = /^worktree (.+)$/m.exec(block)?.[1];
    if (path === undefined) continue;
    const branch = /^branch refs\/heads\/(.+)$/m.exec(block)?.[1];
    const head = /^HEAD ([0-9a-f]{40}|[0-9a-f]{64})$/m.exec(block)?.[1]; // SHA-1 or SHA-256
    const prunable = /^prunable\b/m.test(block);
    trees.push({ path, branch, head, prunable });
  }
  return trees;
}

export class Git {
  constructor(
    private readonly run: Runner,
    readonly cwd: string,
  ) {}

  /** stdout of a git command; a failure ends the script (exit 1) naming the command. */
  async out(args: readonly string[]): Promise<string> {
    const result = await this.run(['git', ...args], { cwd: this.cwd });
    if (result.code !== 0) {
      throw new ScriptExit(
        1,
        `git ${args.join(' ')} failed (${result.code}): ${result.stderr.trim()}`,
      );
    }
    return result.stdout;
  }

  /** True when the git command exits 0. */
  async ok(args: readonly string[]): Promise<boolean> {
    return (await this.run(['git', ...args], { cwd: this.cwd })).code === 0;
  }

  async lines(args: readonly string[]): Promise<string[]> {
    return (await this.out(args)).split('\n').filter((l) => l !== '');
  }

  /** Paths from a git command run with -z: exact bytes, never quoted or escaped. */
  async paths(args: readonly string[]): Promise<string[]> {
    return (await this.out([...args.slice(0, 1), '-z', ...args.slice(1)]))
      .split('\0')
      .filter((l) => l !== '');
  }

  /**
   * The commit a branch is compared with: the PR's base in a GitHub pull_request run (the checkout
   * is the merge commit, its first parent is the base), the branch's tip before a push
   * ($LOL_PUSH_BEFORE, from github.event.before), else the merge base with origin/main.
   * undefined when there is none (a shallow clone, a new branch): callers then check everything.
   */
  async changeBase(
    env: Readonly<Record<string, string | undefined>> = process.env,
  ): Promise<string | undefined> {
    const event = env['GITHUB_EVENT_NAME'];
    // A push may carry many commits: all of them since the old tip, never just the last one's.
    // A new branch (zeros) or an old tip the clone lacks has no base.
    const before = env['LOL_PUSH_BEFORE'] ?? '';
    if (event === 'push' && (!/^[0-9a-f]{40}$/.test(before) || /^0+$/.test(before)))
      return undefined;
    const args =
      event === 'pull_request'
        ? ['rev-parse', '--verify', '--quiet', 'HEAD^1']
        : event === 'push'
          ? ['rev-parse', '--verify', '--quiet', `${before}^{commit}`]
          : ['merge-base', 'HEAD', 'origin/main'];
    const result = await this.run(['git', ...args], { cwd: this.cwd });
    const base = result.stdout.trim();
    return result.code === 0 && base !== '' ? base : undefined;
  }

  /** Changed against base, committed or not, plus untracked; deletions left out. */
  async changedFiles(base: string): Promise<string[]> {
    // --no-renames: a move is a deletion plus an addition, so the old path is never lost.
    const changed = await this.paths([
      'diff',
      '--no-renames',
      '--name-only',
      '--diff-filter=d',
      base,
    ]);
    const untracked = await this.paths(['ls-files', '--others', '--exclude-standard']);
    return [...new Set([...changed, ...untracked])].sort();
  }

  async deletedFiles(base: string): Promise<string[]> {
    return this.paths(['diff', '--no-renames', '--name-only', '--diff-filter=D', base]);
  }

  async worktrees(): Promise<Worktree[]> {
    return parseWorktrees(await this.out(['worktree', 'list', '--porcelain']));
  }

  /** The main checkout (the one holding .git), whichever worktree runs this. */
  async commonRoot(): Promise<string> {
    const common = (
      await this.out(['rev-parse', '--path-format=absolute', '--git-common-dir'])
    ).trim();
    return dirname(common);
  }

  /** src/, tests/ and bench/ C++ files (tracked and new) with their text, for the include graph. */
  async sources(): Promise<Map<string, string>> {
    const files = await this.paths([
      'ls-files',
      '--cached',
      '--others',
      '--exclude-standard',
      '--',
      'src/*.[ch]pp',
      'tests/*.[ch]pp',
      'bench/*.[ch]pp',
    ]);
    const map = new Map<string, string>();
    for (const file of files) {
      try {
        map.set(file, readFileSync(join(this.cwd, file), 'utf8'));
      } catch {
        // listed but deleted from the working tree: it includes nothing
      }
    }
    return map;
  }
}
