// The stale-base revert guard: does a PR, merged onto main, delete lines that main added after the
// PR's merge base? Such a PR never saw those lines, so removing them is a silent revert (a branch
// whose files were copied from an old checkout), not a change anyone reviewed.
// Pure parsers here; the git calls go through a Runner so tests use real throwaway repos.

import type { Runner } from './exec';
import { ScriptExit } from './exit';

/** The old-side line ranges each file loses, from `git diff -U0`: [first line, count]. */
export function parseRemovals(diff: string): Map<string, [number, number][]> {
  const removals = new Map<string, [number, number][]>();
  let file: string | undefined;
  for (const line of diff.split('\n')) {
    if (line.startsWith('--- ')) {
      file = line === '--- /dev/null' ? undefined : line.slice(4).replace(/^a\//, '');
      continue;
    }
    const hunk = /^@@ -(\d+)(?:,(\d+))? \+/.exec(line);
    if (hunk === null || file === undefined) continue;
    const count = hunk[2] === undefined ? 1 : Number(hunk[2]);
    if (count === 0) continue;
    const ranges = removals.get(file) ?? [];
    ranges.push([Number(hunk[1]), count]);
    removals.set(file, ranges);
  }
  return removals;
}

/** The commit of each line in `git blame --porcelain` output, by final line number. */
export function parseBlame(porcelain: string): Map<number, string> {
  const lines = new Map<number, string>();
  for (const line of porcelain.split('\n')) {
    const header = /^([0-9a-f]{40}) \d+ (\d+)(?: \d+)?$/.exec(line);
    if (header !== null) lines.set(Number(header[2]), header[1] ?? '');
  }
  return lines;
}

/** The reason in a `revert-ok: <reason>` line of the PR body, or undefined. */
export function revertOk(body: string): string | undefined {
  return /^\s*revert-ok:\s*(\S.*?)\s*$/im.exec(body)?.[1];
}

export interface Finding {
  readonly file: string;
  readonly line: number;
  readonly commit: string;
  readonly subject: string;
}

export interface GuardRefs {
  /** Main as the PR will merge onto it. */
  readonly main: string;
  /** The PR's head. */
  readonly head: string;
  /** The merged result (CI's merge commit); computed with merge-tree when absent. */
  readonly merged?: string;
}

/** Every line main added after the branch forked that the merged result deletes. */
export async function guard(run: Runner, cwd: string, refs: GuardRefs): Promise<Finding[]> {
  const git = async (args: readonly string[], okCodes = [0]): Promise<string> => {
    const r = await run(['git', ...args], { cwd });
    if (!okCodes.includes(r.code))
      throw new ScriptExit(
        1,
        `git ${args.slice(0, 3).join(' ')} failed (${r.code}): ${r.stderr.trim()}`,
      );
    return r.stdout;
  };
  // Where the branch forked: the parent of its first own commit on its first-parent chain. A
  // later merge of main into the branch moves the merge base but not this, so a branch that merged
  // main and then overwrote its files with stale copies is still caught.
  const own = (await git(['rev-list', '--first-parent', refs.head, `^${refs.main}`]))
    .trim()
    .split('\n');
  const first = own.at(-1) ?? '';
  const base =
    first === ''
      ? (await git(['merge-base', refs.main, refs.head])).trim()
      : (await git(['rev-parse', `${first}^1`])).trim();
  // merge-tree prints the tree first, conflicts or not (exit 1 on a conflict: GitHub says that).
  const merged =
    refs.merged ??
    (await git(['merge-tree', '--write-tree', refs.main, refs.head], [0, 1])).split('\n')[0] ??
    '';
  const diff = await git([
    '-c',
    'core.quotePath=false',
    'diff',
    '-U0',
    '--no-renames',
    '--no-color',
    refs.main,
    merged,
  ]);
  const findings: Finding[] = [];
  const afterBase = new Map<string, boolean>();
  const subjects = new Map<string, string>();
  for (const [file, ranges] of parseRemovals(diff)) {
    for (const [first, count] of ranges) {
      const blame = parseBlame(
        await git(['blame', '--porcelain', '-L', `${first},+${count}`, refs.main, '--', file]),
      );
      for (const [line, commit] of [...blame].sort((a, b) => a[0] - b[0])) {
        let after = afterBase.get(commit);
        if (after === undefined) {
          const r = await run(['git', 'merge-base', '--is-ancestor', commit, base], { cwd });
          after = r.code === 1;
          if (r.code > 1)
            throw new ScriptExit(1, `git merge-base --is-ancestor failed: ${r.stderr.trim()}`);
          afterBase.set(commit, after);
        }
        if (!after) continue;
        let subject = subjects.get(commit);
        if (subject === undefined) {
          subject = (await git(['log', '-1', '--format=%s', commit])).trim();
          subjects.set(commit, subject);
        }
        findings.push({ file, line, commit, subject });
      }
    }
  }
  return findings;
}
