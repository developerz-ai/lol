// Was the file of a test that failed, or a helper it uses, changed on main since? Asked of the local clone alone: what it
// does not know, or cannot tell for sure, is undefined and never a guess.

import { posix } from 'node:path';
import type { Runner } from './exec';
import { INCLUDE, resolveInclude } from './includes';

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

export interface Changed {
  readonly what: 'test file' | 'helper';
  /** The newest commit on main that changed it, abbreviated. */
  readonly commit: string;
}

/** What only tests use, by where it is or how it is called: not the code they are about. */
const HELPERS = [
  /^tests\/.+\.hpp$/,
  /(^|\/)(test|testing)\/.+\.tsx?$/,
  /(^|\/)(fake-[^/]+|[^/]+-fixture)\.tsx?$/,
];
const IMPORT = /\bfrom '(\.[^']+)'/g;

type Git = (...args: string[]) => ReturnType<Runner>;

/** The helpers `file` uses at `commit`, directly or through another one. */
async function helpersAt(git: Git, commit: string, file: string): Promise<string[]> {
  const tree = await git('ls-tree', '-r', '-z', '--name-only', commit);
  const helpers = tree.stdout.split('\0').filter((path) => HELPERS.some((is) => is.test(path)));
  const lines = new Map([file, ...helpers].map((path) => [path, '']));
  const uses = `^[[:blank:]]*#[[:blank:]]*include[[:blank:]]*"|from '\\.`;
  const all = [...lines.keys()].map((path) => `:(literal)${path}`);
  const found = await git('grep', '--no-color', '-zE', uses, commit, '--', ...all);
  for (const hit of found.stdout.split('\n')) {
    const [where = '', line = ''] = hit.split('\0'); // <commit>:<path> NUL <line>
    const path = where.slice(commit.length + 1);
    if (lines.has(path)) lines.set(path, `${lines.get(path)}${line}\n`);
  }
  const known = (path: string): boolean => lines.has(path);
  const used = new Set([file]);
  for (const user of used) {
    const text = lines.get(user) ?? '';
    for (const [, name = ''] of text.matchAll(INCLUDE)) {
      const header = resolveInclude(user, name, known);
      if (header !== undefined) used.add(header);
    }
    for (const [, name = ''] of text.matchAll(IMPORT)) {
      const path = posix.join(posix.dirname(user), name);
      const module = [path, `${path}.ts`, `${path}.tsx`].find(known);
      if (module !== undefined) used.add(module);
    }
  }
  used.delete(file);
  return [...used];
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
 * The newest commit on main that changed the test's file after the run that failed, else the newest
 * that changed a helper the file used then. That it mended the test is for the reader to find out.
 * undefined when the clone lacks the run's commit, when not exactly one test file there has the name
 * (one broken over two lines, one made at run time), and when main's files are still those of the run.
 */
export async function changedSince(
  run: Runner,
  root: string,
  { test, commit, at }: FailedIn,
): Promise<Changed | undefined> {
  const git: Git = (...args) => run(['git', ...args], { cwd: root });
  const names = literals(test).flatMap((l) => ['-e', l]);
  const found = await git('grep', '--no-color', '-lzF', ...names, commit, '--', ...TEST_FILES);
  const [first, ...others] = found.stdout.split('\0').filter((f) => f !== '');
  if (found.code !== 0 || first === undefined || others.length > 0) return undefined;
  const file = first.slice(commit.length + 1); // grep says <commit>:<path>

  const newest = async (paths: readonly string[]): Promise<string | undefined> => {
    // A pull request lands as another commit with the same file: that is no change to what failed.
    const literal = paths.map((p) => `:(literal)${p}`);
    const differ = await git(
      'diff-tree',
      '-r',
      '-z',
      '--name-only',
      commit,
      MAIN,
      '--',
      ...literal,
    );
    const changed = differ.stdout.split('\0').filter((p) => p !== '');
    if (differ.code !== 0 || changed.length === 0) return undefined;
    // After the run was created, too: a pull request's run had what main was then, which its own
    // head may lack. Not after it failed: a run that is made again tests the same merge.
    const since = ['rev-list', '--max-count=1', '--abbrev-commit', `--since=${at}`];
    const on = changed.map((p) => `:(literal)${p}`);
    const last = await git(...since, `${commit}..${MAIN}`, '--', ...on);
    return last.code === 0 ? last.stdout.trim() || undefined : undefined;
  };

  const own = await newest([file]);
  if (own !== undefined) return { what: 'test file', commit: own };
  const helpers = await helpersAt(git, commit, file);
  const helper = helpers.length === 0 ? undefined : await newest(helpers);
  return helper === undefined ? undefined : { what: 'helper', commit: helper };
}
