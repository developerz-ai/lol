import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { type Runner, run } from './exec';
import {
  guard,
  localRefs,
  overrideBody,
  parseBlame,
  parseNumstat,
  parseRemovals,
  revertOk,
  verdict,
} from './revert-guard';

describe('parsers', () => {
  test('parseRemovals: old-side ranges from hunk headers only; a removed "-- " line is content', () => {
    const diff = [
      'diff --git a/q.sql b/q.sql',
      '--- a/q.sql',
      '+++ b/q.sql',
      '@@ -3 +2,0 @@',
      '--- a comment',
      '@@ -7,2 +6,3 @@',
      '-x',
      '@@ -9,0 +11,2 @@',
    ].join('\n');
    expect(parseRemovals(diff)).toEqual([
      [3, 1],
      [7, 2],
    ]);
  });

  test('parseNumstat: exact paths (tabs included), renames as old and new, additions skipped', () => {
    const z = [
      '1\t2\ta\tb.txt',
      '3\t0\tnew.txt',
      '0\t1\t',
      'old.md',
      'new.md',
      '-\t-\tlogo.png',
      '',
    ].join('\0');
    expect(parseNumstat(z)).toEqual([
      ['a\tb.txt', 'a\tb.txt'],
      ['old.md', 'new.md'],
      ['logo.png', 'logo.png'],
    ]);
  });

  test('parseBlame: commit per final line', () => {
    const a = 'a'.repeat(40);
    const b = 'b'.repeat(40);
    const porcelain = `${a} 1 4 2\nauthor x\n\tline\n${b} 9 5 1\n\tother\n${a} 2 6\n\tthird\n`;
    expect([...parseBlame(porcelain)]).toEqual([
      [4, a],
      [5, b],
      [6, a],
    ]);
  });

  test('revertOk: the reason of a revert-ok line, anywhere in the body', () => {
    expect(revertOk('Summary\n\nrevert-ok: drops the old banner on purpose\n')).toBe(
      'drops the old banner on purpose',
    );
    expect(revertOk('revert-ok:\n')).toBeUndefined();
    // A blank marker never takes the next line as its reason.
    expect(revertOk('revert-ok:\nordinary prose\n')).toBeUndefined();
    expect(revertOk('no override here')).toBeUndefined();
  });
});

// A repo where main moves on after a branch forks, and branches that revert it or not.
const scratch = mkdtempSync(join(tmpdir(), 'lol-revert-'));
const env = {
  GIT_AUTHOR_NAME: 't',
  GIT_AUTHOR_EMAIL: 't@example.com',
  GIT_COMMITTER_NAME: 't',
  GIT_COMMITTER_EMAIL: 't@example.com',
};
const git = async (...args: string[]): Promise<string> => {
  const r = await run(['git', ...args], { cwd: scratch, env });
  if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
  return r.stdout.trim();
};
const write = (file: string, text: string): void => writeFileSync(join(scratch, file), text);
const commit = async (message: string): Promise<void> => {
  await git('add', '-A');
  await git('commit', '-qm', message);
};

beforeAll(async () => {
  await git('init', '-q', '-b', 'main');
  write('a.txt', 'one\ntwo\nthree\n');
  write('keep.txt', 'k\n');
  await commit('base');
  await git('branch', 'fork-point');
  write('a.txt', 'one\ntwo\nbump action to v5\nthree\n');
  write('b.txt', 'docs line\n');
  await commit('ci: bump the pages action');
  // clean: a branch from the fork that changes something else only.
  await git('switch', '-q', '-c', 'clean', 'fork-point');
  write('keep.txt', 'k\nmore\n');
  await commit('feat: more');
  // stale: merges main, then copies the fork-time files back over it.
  await git('switch', '-q', '-c', 'stale', 'fork-point');
  write('keep.txt', 'k\nmine\n');
  await commit('feat: mine');
  await git('merge', '-q', '--no-edit', 'main');
  write('a.txt', 'one\ntwo\nthree\n');
  unlinkSync(join(scratch, 'b.txt'));
  await commit('feat: files from my old checkout');
  // moved: its own commit first (so its fork point stays before the bump), then main merged in,
  // then a pure rename: main's lines move intact.
  await git('switch', '-q', '-c', 'moved', 'fork-point');
  write('keep.txt', 'k\nmoved\n');
  await commit('feat: before the move');
  await git('merge', '-q', '--no-edit', 'main');
  await git('mv', 'a.txt', 'renamed.txt');
  await commit('refactor: rename a');
  // moved-lossy: the same, but the rename also drops the line main added.
  await git('switch', '-q', '-c', 'moved-lossy', 'moved');
  write('renamed.txt', 'one\ntwo\nthree\n');
  await commit('refactor: rename a, losing a line');
  // conflict: deletes b.txt's line differently from main: merge-tree conflicts.
  await git('switch', '-q', '-c', 'conflict', 'fork-point');
  write('a.txt', 'one\ntwo\nmy own third line\nthree\n');
  await commit('feat: clash');
  // own: a branch from main's tip that deletes a line it saw: an ordinary change.
  await git('switch', '-q', '-c', 'own', 'main');
  write('a.txt', 'one\nthree\n');
  await commit('refactor: drop two');
  await git('switch', '-q', 'main');
}, 60_000);
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

describe('guard', () => {
  test('a branch that merged main, then restored stale files: each reverted line, with its commit', async () => {
    const findings = await guard(run, scratch, { main: 'main', head: 'stale' });
    expect(findings.map((f) => `${f.file}:${f.line} ${f.subject}`)).toEqual([
      'a.txt:3 ci: bump the pages action',
      'b.txt:1 ci: bump the pages action',
    ]);
  }, 30_000);

  test("a stale branch that leaves main's lines alone, or one deleting what it saw, passes", async () => {
    expect(await guard(run, scratch, { main: 'main', head: 'clean' })).toEqual([]);
    expect(await guard(run, scratch, { main: 'main', head: 'own' })).toEqual([]);
  }, 30_000);

  test("a rename carrying main's lines loses nothing; one dropping a main line is caught", async () => {
    expect(await guard(run, scratch, { main: 'main', head: 'moved' })).toEqual([]);
    const lossy = await guard(run, scratch, { main: 'main', head: 'moved-lossy' });
    expect(lossy.map((f) => `${f.file}:${f.line} ${f.subject}`)).toEqual([
      'a.txt:3 ci: bump the pages action',
    ]);
  }, 30_000);

  test('a conflicted merge is never graded from its provisional tree', async () => {
    const error = await guard(run, scratch, { main: 'main', head: 'conflict' }).catch(
      (e: unknown) => e,
    );
    expect((error as Error).message).toContain('conflicts with main');
  }, 30_000);

  test('CI form: an explicit merged commit is compared with main', async () => {
    await git('switch', '-q', '-c', 'merged', 'main');
    await git('merge', '-q', '--no-edit', 'stale');
    await git('switch', '-q', 'main');
    const findings = await guard(run, scratch, { main: 'main', head: 'stale', merged: 'merged' });
    expect(findings.length).toBe(2);
  }, 30_000);
});

describe('verdict', () => {
  const eventDir = mkdtempSync(join(tmpdir(), 'lol-revert-event-'));
  const eventPath = join(eventDir, 'event.json');
  afterAll(() => rmSync(eventDir, { recursive: true, force: true }));
  const pinBody = (body: string | null): void => {
    writeFileSync(eventPath, JSON.stringify({ pull_request: { number: 41, body } }));
  };
  // The live body changes between attempts; the event payload does not. The old code read this
  // with `gh pr view` at job time, so attempt 2 turned the same findings green.
  const liveBodies = ['no override here', 'revert-ok: edited after the red attempt'];
  let reads = 0;
  const changingGh: Runner = async (argv, options) => {
    if (argv[0] === 'gh')
      return {
        code: 0,
        stdout: liveBodies[Math.min(reads++, liveBodies.length - 1)] ?? '',
        stderr: '',
        timedOut: false,
        ms: 0,
      };
    return run(argv, options);
  };
  const refs = { main: 'main', head: 'stale' };
  const ciEnv = { GITHUB_EVENT_PATH: eventPath, GITHUB_ACTIONS: 'true' };

  test('a re-run on the same event cannot flip a red verdict with a live body edit', async () => {
    pinBody('no override here');
    const first = await verdict(changingGh, scratch, refs, '41', ciEnv);
    // The next live gh read would return the revert-ok body; the pinned event must not see it.
    const second = await verdict(changingGh, scratch, refs, '41', ciEnv);
    expect(first.findings.map((f) => f.file)).toEqual(['a.txt', 'b.txt']);
    expect(first.reason).toBeUndefined();
    expect(second).toEqual(first);
  }, 30_000);

  test('a pin with revert-ok waives the findings on every attempt, from the pinned body', async () => {
    pinBody('Summary\n\nrevert-ok: edits kept from #38\n');
    const first = await verdict(changingGh, scratch, refs, '41', ciEnv);
    const second = await verdict(changingGh, scratch, refs, '41', ciEnv);
    expect(first.findings.length).toBe(2);
    expect(first.reason).toBe('edits kept from #38');
    expect(second).toEqual(first);
  }, 30_000);

  test('a clean branch with no findings needs no override body at all', async () => {
    expect(await verdict(run, scratch, { main: 'main', head: 'clean' }, '41', ciEnv)).toEqual({
      findings: [],
      reason: undefined,
    });
  }, 30_000);

  test('an event payload without a string pull_request.body fails loudly', async () => {
    for (const payload of ['{}', '{"pull_request":{}}', '{"pull_request":{"body":null}}', '{']) {
      writeFileSync(eventPath, payload);
      const error = await verdict(run, scratch, refs, '41', ciEnv).catch((e: unknown) => e);
      expect((error as Error).message).toContain('GITHUB_EVENT_PATH has no pull_request.body');
    }
  }, 30_000);

  test('without an event payload, a local run still reads the PR body with gh', async () => {
    reads = 0;
    expect(await overrideBody(changingGh, scratch, '41', {})).toBe(liveBodies[0] ?? '');
    expect(await overrideBody(changingGh, scratch, '41', {})).toBe(liveBodies[1] ?? '');
  });
});

describe('localRefs', () => {
  const clone = mkdtempSync(join(tmpdir(), 'lol-revert-clone-'));
  afterAll(() => rmSync(clone, { recursive: true, force: true }));

  test('a named PR is graded by its own head, not by what is checked out', async () => {
    await git('update-ref', 'refs/pull/7/head', 'stale');
    await git('clone', '-q', '--branch', 'clean', scratch, clone);
    // ls-remote lists this branch for refs/pull/9/head: still no PR #9.
    await git('branch', 'archive/refs/pull/9/head', 'stale');
    const missing = await localRefs(run, clone, '9').catch((e: unknown) => e);
    expect(String(missing)).toContain('no PR #9 on origin');

    expect(await guard(run, clone, await localRefs(run, clone, undefined))).toEqual([]);
    // Another agent's fetch in the same checkout, after each of ours, must not change the answer.
    const busy: typeof run = async (argv, options) => {
      const result = await run(argv, options);
      await run(['git', 'fetch', '--quiet', 'origin', 'clean'], { cwd: clone });
      return result;
    };
    const refs = await localRefs(busy, clone, '7');
    expect(refs.head).toBe(await git('rev-parse', 'stale'));
    expect((await guard(run, clone, refs)).map((f) => f.file)).toEqual(['a.txt', 'b.txt']);
  }, 30_000);
});
