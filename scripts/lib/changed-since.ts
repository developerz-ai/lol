// Was the file of a test that failed changed on main since? Asked of the local clone alone: what it
// does not know, or cannot tell for sure, is undefined and never a guess.

import type { Runner } from './exec';

const TEST_FILES = ['*_test.cpp', '*.test.ts', '*.test.tsx'];
const MAIN = 'refs/remotes/origin/main';

/** A test as a log names it, and the run it failed in. */
export interface FailedIn {
  readonly test: string;
  /** The head of the run. */
  readonly commit: string;
  /** ISO time the run was created. */
  readonly at: string;
}

/**
 * How a file may write the name: whole, in one pair of quotes. Bun puts the describe blocks before
 * it ("outer > title"), and a title may hold a " > " of its own, so each tail counts as one.
 */
const literals = (test: string): string[] => {
  const parts = test.split(' > ');
  return parts
    .map((_, i) => parts.slice(i).join(' > '))
    .flatMap((name) => ['"', "'", '`'].map((quote) => `${quote}${name}${quote}`));
};

/**
 * The newest commit on main, abbreviated, that changed the test's file after the run that failed.
 * That it mended the test is for the reader to find out. undefined when the clone lacks the run's
 * commit, when not exactly one test file there has the name (one broken over two lines, one made at
 * run time), and when main's file is still the one that failed.
 */
export async function changedSince(
  run: Runner,
  root: string,
  { test, commit, at }: FailedIn,
): Promise<string | undefined> {
  const git = (...args: string[]) => run(['git', ...args], { cwd: root });
  const names = literals(test).flatMap((l) => ['-e', l]);
  const found = await git('grep', '--no-color', '-lzF', ...names, commit, '--', ...TEST_FILES);
  const [file, ...others] = found.stdout.split('\0').filter((f) => f !== '');
  if (found.code !== 0 || file === undefined || others.length > 0) return undefined;
  const path = `:(literal)${file.slice(commit.length + 1)}`; // grep says <commit>:<path>
  // A pull request lands as another commit with the same file: that is no change to what failed.
  const differs = await git('diff-tree', '-r', '--quiet', commit, MAIN, '--', path);
  if (differs.code !== 1) return undefined;
  // After the run was created, too: a pull request's run had what main was then, which its own head
  // may lack. Not after it failed: a run that is made again tests the same merge.
  const newest = ['rev-list', '--max-count=1', '--abbrev-commit', `--since=${at}`];
  const changed = await git(...newest, `${commit}..${MAIN}`, '--', path);
  return changed.code === 0 ? changed.stdout.trim() || undefined : undefined;
}
