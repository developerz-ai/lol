// The stale-base revert guard: does a PR, merged onto main, delete lines that main added after the
// PR's merge base? Such a PR never saw those lines, so removing them is a silent revert (a branch
// whose files were copied from an old checkout), not a change anyone reviewed.
// Pure parsers here; the git calls go through a Runner so tests use real throwaway repos.

import { readFileSync } from 'node:fs';
import type { Runner } from './exec';
import { red, ScriptExit } from './exit';

/**
 * The old-side line ranges one file's `git diff -U0` loses: [first line, count]. Only hunk headers
 * count, and only after the first one: a removed line starting `-- ` is content, not a header.
 */
export function parseRemovals(diff: string): [number, number][] {
  const ranges: [number, number][] = [];
  for (const line of diff.split('\n')) {
    const hunk = /^@@ -(\d+)(?:,(\d+))? \+\d+(?:,\d+)? @@/.exec(line);
    if (hunk === null) continue;
    const count = hunk[2] === undefined ? 1 : Number(hunk[2]);
    if (count > 0) ranges.push([Number(hunk[1]), count]);
  }
  return ranges;
}

/**
 * The changed files of `git diff --numstat -z -M`: [old path, new path] (equal unless renamed),
 * exact bytes, for the ones that lose lines.
 */
export function parseNumstat(z: string): [string, string][] {
  const out: [string, string][] = [];
  const parts = z.split('\0');
  for (let i = 0; i < parts.length; i += 1) {
    const head = parts[i] ?? '';
    if (head === '') continue;
    // Only the first two tabs separate fields: a path may hold tabs of its own.
    const m = /^([^\t]*)\t([^\t]*)\t([\s\S]*)$/.exec(head);
    const deleted = m?.[2];
    let from = m?.[3] ?? '';
    let to = from;
    if (from === '') {
      // A rename: "added<TAB>deleted<TAB>" then the old and the new path as their own fields.
      from = parts[i + 1] ?? '';
      to = parts[i + 2] ?? '';
      i += 2;
    }
    if (deleted !== '0') out.push([from, to]); // "-" (binary) counts as losing lines
  }
  return out;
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
  // The reason on the marker's own line: a blank marker never borrows the next line's prose.
  return /^[ \t]*revert-ok:[ \t]*(\S[^\n]*?)[ \t]*$/im.exec(body)?.[1];
}

/**
 * The PR body the override marker is read from. In a `pull_request` job the persisted event payload
 * is the only source: a re-run replays that payload, so a `revert-ok:` added to the live PR after
 * the first attempt cannot flip the verdict. Locally, where there is no event payload, `gh pr view`
 * reads the branch's PR, if any.
 */
export async function overrideBody(
  run: Runner,
  cwd: string,
  pr: string | undefined,
  env: Readonly<Record<string, string | undefined>>,
): Promise<string> {
  const eventPath = env['GITHUB_EVENT_PATH'];
  if (eventPath === undefined) {
    const r = await run(
      ['gh', 'pr', 'view', ...(pr === undefined ? [] : [pr]), '--json', 'body', '--jq', '.body'],
      { cwd },
    );
    // Locally a branch may have no PR yet: no body, no override. In Actions without an event
    // payload the pinned source is missing, so never silently grade from a live call.
    if (r.code !== 0) {
      if (env['GITHUB_ACTIONS'] !== undefined)
        throw red(`bin/revert-guard: gh pr view failed: ${r.stderr.trim()}`);
      return '';
    }
    return r.stdout;
  }
  let payload: unknown;
  try {
    payload = JSON.parse(readFileSync(eventPath, 'utf8')) as unknown;
  } catch {
    throw red(`bin/revert-guard: GITHUB_EVENT_PATH has no pull_request.body`);
  }
  const body = (payload as { pull_request?: { body?: unknown } } | null)?.pull_request?.body;
  if (typeof body !== 'string')
    throw red(`bin/revert-guard: GITHUB_EVENT_PATH has no pull_request.body`);
  return body;
}

export interface Verdict {
  readonly findings: readonly Finding[];
  readonly reason: string | undefined;
}

/** The guard's findings and the override reason, from inputs fixed by the run's event. */
export async function verdict(
  run: Runner,
  cwd: string,
  refs: GuardRefs,
  pr: string | undefined,
  env: Readonly<Record<string, string | undefined>>,
): Promise<Verdict> {
  const findings = await guard(run, cwd, refs);
  if (findings.length === 0) return { findings, reason: undefined };
  return { findings, reason: revertOk(await overrideBody(run, cwd, pr, env)) };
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

/**
 * What a local run grades: the PR's own head, fetched from origin, when a PR is named, whatever is
 * checked out here; else the checkout.
 */
export async function localRefs(
  run: Runner,
  cwd: string,
  pr: string | undefined,
): Promise<GuardRefs> {
  if (pr === undefined) return { main: 'origin/main', head: 'HEAD' };
  // The sha from the remote, never FETCH_HEAD: agents share a checkout, and another fetch in it
  // would swap the head under this run.
  const ref = `refs/pull/${pr}/head`;
  const listed = await run(['git', 'ls-remote', 'origin', ref], { cwd });
  // ls-remote matches by suffix: a branch named archive/refs/pull/7/head is not PR #7.
  const head = listed.stdout
    .split('\n')
    .map((l) => l.split('\t'))
    .find(([, name]) => name === ref)?.[0];
  if (listed.code !== 0 || head === undefined)
    throw red(`bin/revert-guard: no PR #${pr} on origin: ${listed.stderr.trim()}`);
  const fetched = await run(['git', 'fetch', '--quiet', 'origin', head], { cwd });
  if (fetched.code !== 0)
    throw red(`bin/revert-guard: cannot fetch PR #${pr}: ${fetched.stderr.trim()}`);
  return { main: 'origin/main', head };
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
  let merged = refs.merged;
  if (merged === undefined) {
    // A conflicted merge-tree result is provisional (it may keep main's side of a file the branch
    // deleted): never graded. GitHub cannot merge it either.
    const r = await run(['git', 'merge-tree', '--write-tree', refs.main, refs.head], { cwd });
    if (r.code === 1)
      throw new ScriptExit(
        1,
        `bin/revert-guard: ${refs.head} conflicts with ${refs.main}: rebase first`,
      );
    if (r.code !== 0)
      throw new ScriptExit(1, `git merge-tree failed (${r.code}): ${r.stderr.trim()}`);
    merged = r.stdout.split('\n')[0] ?? '';
  }
  // Renames detected (-M): a file moved with main's lines intact loses nothing.
  const files = parseNumstat(await git(['diff', '--numstat', '-z', '-M', refs.main, merged]));
  const findings: Finding[] = [];
  const afterBase = new Map<string, boolean>();
  const subjects = new Map<string, string>();
  for (const [from, to] of files) {
    const paths = from === to ? [from] : [from, to];
    // Literal pathspecs: `notes[1].md` names that file, not a glob matching notes1.md.
    const diff = await git([
      '--literal-pathspecs',
      'diff',
      '-U0',
      '-M',
      '--no-color',
      refs.main,
      merged,
      '--',
      ...paths,
    ]);
    for (const [first, count] of parseRemovals(diff)) {
      const blame = parseBlame(
        await git([
          '--literal-pathspecs',
          'blame',
          '--porcelain',
          '-L',
          `${first},+${count}`,
          refs.main,
          '--',
          from,
        ]),
      );
      for (const [line, commit] of [...blame].sort((a, b) => a[0] - b[0])) {
        let after = afterBase.get(commit);
        if (after === undefined) {
          const r = await run(['git', 'merge-base', '--is-ancestor', commit, base], { cwd });
          if (r.code > 1)
            throw new ScriptExit(1, `git merge-base --is-ancestor failed: ${r.stderr.trim()}`);
          after = r.code === 1;
          afterBase.set(commit, after);
        }
        if (!after) continue;
        let subject = subjects.get(commit);
        if (subject === undefined) {
          subject = (await git(['log', '-1', '--format=%s', commit])).trim();
          subjects.set(commit, subject);
        }
        findings.push({ file: from, line, commit, subject });
      }
    }
  }
  return findings;
}
