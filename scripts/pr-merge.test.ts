// bin/pr-merge against a fake gh: a green head is merged only when it contains the base's tip.
import { describe, expect, test } from 'bun:test';
import { ScriptExit } from './lib/exit';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { mergePr } from './pr-merge';
import type { Deps } from './pr-wait';

const sha = (c: string): string => c.repeat(40);

interface World {
  head: string;
  /** The base's tip now. */
  tip: string;
  /** Per head: the base tip it contains. */
  built: Map<string, string>;
  /** Heads whose check failed. */
  red: Set<string>;
  /** Called on each read of the PR, before it is answered. */
  onView?: () => void;
  /** Called on each checks read of a head, to move the base during a wait. */
  onChecks?: (head: string) => void;
  /** update-branch refuses (a conflict with the base). */
  conflict?: boolean;
  merged?: string;
  /** gh pr merge succeeds but a merge queue takes the PR: it stays OPEN. */
  queue?: boolean;
  updates: number;
}

function world(over: Partial<World> = {}): World {
  const head = over.head ?? sha('a');
  return {
    head,
    tip: sha('1'),
    built: new Map([[head, sha('1')]]),
    red: new Set(),
    updates: 0,
    ...over,
  };
}

function deps(w: World): { deps: Deps; out: string[]; calls: string[] } {
  const out: string[] = [];
  let clock = 0;
  let next = 0;
  const fake = fakeRunner((argv) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh pr view') && cmd.includes('mergeCommit'))
      return {
        stdout: JSON.stringify(
          w.merged === undefined
            ? { state: 'OPEN', mergeCommit: null }
            : { state: 'MERGED', mergeCommit: { oid: sha('m') } },
        ),
      };
    if (cmd.startsWith('gh pr view')) {
      w.onView?.();
      return {
        stdout: JSON.stringify({
          number: 7,
          url: 'https://github.com/o/r/pull/7',
          headRefOid: w.head,
          headRefName: 'feat/x',
          baseRefName: 'main',
          state: w.merged === undefined ? 'OPEN' : 'MERGED',
          mergeable: 'MERGEABLE',
        }),
      };
    }
    const compare =
      /^gh api repos\/\{owner\}\/\{repo\}\/compare\/main\.\.\.(\w+) --jq \.behind_by$/.exec(cmd);
    if (compare) return { stdout: `${w.built.get(compare[1] ?? '') === w.tip ? 0 : 2}\n` };
    if (cmd.startsWith('gh pr update-branch')) {
      if (w.conflict) return { code: 1, stderr: 'merge conflict between base and head\n' };
      w.updates++;
      w.head = sha(String.fromCharCode(98 + next++)); // b, c, …
      w.built.set(w.head, w.tip);
      return {};
    }
    if (cmd.startsWith('gh pr checks')) {
      w.onChecks?.(w.head);
      const bucket = w.red.has(w.head) ? 'fail' : 'pass';
      return {
        code: bucket === 'fail' ? 1 : 0,
        stdout: JSON.stringify([{ name: 'check', bucket, link: 'https://example.com/x' }]),
      };
    }
    if (cmd.startsWith('gh api --paginate repos/')) return { stdout: '' };
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql')) return { stdout: '' };
    if (cmd.startsWith('gh pr merge')) {
      if (!w.queue) w.merged = w.head;
      return {};
    }
    return undefined;
  });
  return {
    deps: {
      gh: new Gh(fake.run),
      listen: () => ({
        attached: Promise.resolve(),
        done: Promise.resolve(8),
        stop: () => undefined,
      }),
      now: () => clock,
      sleep: async (ms) => {
        clock += ms;
      },
      write: (t) => out.push(t),
      required: ['check'],
      requireDz: false,
    },
    out,
    get calls() {
      return fake.calls.map(line);
    },
  };
}

const merges = (calls: string[]): string[] => calls.filter((c) => c.startsWith('gh pr merge'));

describe('mergePr: failures first', () => {
  test('a green head the base moved past is not merged: the branch is updated first', async () => {
    const w = world({ tip: sha('2') }); // main moved since the head's CI
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(0);
    expect(w.updates).toBe(1);
    expect(merges(d.calls)).toEqual([
      `gh pr merge https://github.com/o/r/pull/7 --squash --delete-branch --match-head-commit ${sha('b')}`,
    ]);
    expect(d.out.join('')).toContain('main has 2 commit(s) that aaaaaaaaa lacks');
  });

  test('the base moving during the wait updates again before any merge', async () => {
    const w = world();
    let moved = false;
    w.onChecks = (head) => {
      if (head === sha('a') && !moved) {
        moved = true;
        w.tip = sha('3'); // another PR merged while this one was waiting
      }
    };
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(0);
    expect(w.updates).toBe(1);
    expect(w.merged).toBe(sha('b'));
  });

  test('a red head is never merged, and its verdict is the exit', async () => {
    const w = world({ red: new Set([sha('a')]) });
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(1);
    expect(merges(d.calls)).toEqual([]);
    expect(d.out.join('')).toContain(': failing');
  });

  test('a conflict with the base ends it, unmerged', async () => {
    const w = world({ tip: sha('2'), conflict: true });
    const d = deps(w);
    await expect(mergePr(d.deps, 7, 3_600_000)).rejects.toBeInstanceOf(ScriptExit);
    expect(merges(d.calls)).toEqual([]);
  });

  test('a head GitHub never shows updated is an error, not a merge of the old one', async () => {
    const w = world({ tip: sha('2') });
    const d = deps(w);
    const real = d.deps.gh.updateBranch.bind(d.deps.gh);
    d.deps.gh.updateBranch = async (url) => {
      await real(url);
      w.head = sha('a'); // GitHub still shows the old head
    };
    await expect(mergePr(d.deps, 7, 3_600_000)).rejects.toThrow('still shows head');
    expect(merges(d.calls)).toEqual([]);
  });

  test('a merge a queue took is reported as not merged yet, exit 1', async () => {
    const w = world({ queue: true });
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(1);
    expect(d.out.join('')).toContain('queued at head');
    expect(d.out.join('')).not.toContain('merge sha');
  });

  test('a head other than the one the verdict is of is not merged', async () => {
    // The verdict is of B (pushed during the wait); A, never reviewed, is back before the merge.
    const w = world();
    let views = 0;
    w.onView = () => {
      views++;
      if (views === 2) w.head = sha('f'); // pushed: the wait reads B and calls it green
      if (views === 4) w.head = sha('a'); // A is back right after that verdict
      w.built.set(w.head, w.tip);
    };
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(0);
    expect(views).toBeGreaterThan(4); // waited again, for a verdict of A itself
    expect(merges(d.calls)).toEqual([
      `gh pr merge https://github.com/o/r/pull/7 --squash --delete-branch --match-head-commit ${sha('a')}`,
    ]);
  });
});

describe('mergePr', () => {
  test('a green head that contains the base tip merges at once, pinned to that head', async () => {
    const w = world();
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(0);
    expect(w.updates).toBe(0);
    expect(merges(d.calls)).toEqual([
      `gh pr merge https://github.com/o/r/pull/7 --squash --delete-branch --match-head-commit ${sha('a')}`,
    ]);
    expect(d.out.join('')).toContain(`merge sha ${sha('m')}`);
    expect(d.out.join('')).not.toContain('  merge: ');
  });

  test('an already merged PR is done', async () => {
    const w = world({ merged: sha('a') });
    const d = deps(w);
    expect(await mergePr(d.deps, 7, 3_600_000)).toBe(0);
    expect(merges(d.calls)).toEqual([]);
  });
});
