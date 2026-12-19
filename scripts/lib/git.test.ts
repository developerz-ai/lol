import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import { ScriptExit } from './exit';
import { Git, parseWorktrees } from './git';

describe('parseWorktrees', () => {
  test('branches and detached heads', () => {
    const porcelain = [
      'worktree /r',
      'HEAD aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
      'branch refs/heads/main',
      '',
      'worktree /r/.claude/worktrees/x',
      'HEAD dddddddddddddddddddddddddddddddddddddddd',
      'detached',
      'prunable gitdir file points to non-existent location',
      '',
    ].join('\n');
    expect(parseWorktrees(porcelain)).toEqual([
      {
        path: '/r',
        branch: 'main',
        head: 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
        prunable: false,
      },
      {
        path: '/r/.claude/worktrees/x',
        branch: undefined,
        head: 'dddddddddddddddddddddddddddddddddddddddd',
        prunable: true,
      },
    ]);
  });
});

describe('Git on a throwaway repo', () => {
  let dir: string;
  let git: Git;
  const env = {
    HOME: '',
    GIT_CONFIG_NOSYSTEM: '1',
    GIT_AUTHOR_NAME: 't',
    GIT_AUTHOR_EMAIL: 't@example.com',
    GIT_COMMITTER_NAME: 't',
    GIT_COMMITTER_EMAIL: 't@example.com',
  };
  const sh = async (...args: string[]): Promise<void> => {
    const r = await run(['git', ...args], { cwd: dir, env: { ...env, HOME: dir } });
    if (r.code !== 0) throw new Error(r.stderr);
  };

  beforeAll(async () => {
    dir = mkdtempSync(join(tmpdir(), 'lol-git-'));
    await sh('init', '-q', '-b', 'main');
    mkdirSync(join(dir, 'src/lol/a'), { recursive: true });
    writeFileSync(join(dir, 'src/lol/a/a.cpp'), '#include "lol/a/a.hpp"\n');
    writeFileSync(join(dir, 'src/lol/a/a.hpp'), '#pragma once\n');
    mkdirSync(join(dir, 'bench'));
    writeFileSync(join(dir, 'bench/b.cpp'), '// bench\n');
    writeFileSync(join(dir, 'gone.txt'), 'x\n');
    await sh('add', '-A');
    await sh('commit', '-qm', 'base');
    git = new Git(run, dir);
  });
  afterAll(() => rmSync(dir, { recursive: true, force: true }));

  test('a failing command ends the script naming it', async () => {
    const error = await git.out(['rev-parse', 'nope']).catch((e: unknown) => e);
    expect(error).toBeInstanceOf(ScriptExit);
    expect((error as ScriptExit).message).toContain('git rev-parse nope failed');
  });

  test('no origin: no change base, so callers check everything', async () => {
    expect(await git.changeBase({})).toBeUndefined();
  });

  test('a push is compared with the tip before it, all its commits; none known: everything', async () => {
    const first = (await git.out(['rev-parse', 'HEAD'])).trim();
    await sh('commit', '-q', '--allow-empty', '-m', 'one');
    await sh('commit', '-q', '--allow-empty', '-m', 'two');
    const push = { GITHUB_EVENT_NAME: 'push' };
    expect(await git.changeBase({ ...push, LOL_PUSH_BEFORE: first })).toBe(first);
    expect(await git.changeBase(push)).toBeUndefined();
    expect(await git.changeBase({ ...push, LOL_PUSH_BEFORE: '0'.repeat(40) })).toBeUndefined();
    expect(await git.changeBase({ ...push, LOL_PUSH_BEFORE: 'f'.repeat(40) })).toBeUndefined();
    expect(await git.changeBase({ ...push, LOL_PUSH_BEFORE: 'HEAD~2' })).toBeUndefined();
    const parent = (await git.out(['rev-parse', 'HEAD^1'])).trim();
    expect(await git.changeBase({ GITHUB_EVENT_NAME: 'pull_request' })).toBe(parent);
  });

  test('changed files: modified, untracked; deletions apart', async () => {
    const base = (await git.out(['rev-parse', 'HEAD'])).trim();
    writeFileSync(join(dir, 'src/lol/a/a.cpp'), '// edit\n');
    writeFileSync(join(dir, 'new.txt'), 'n\n');
    rmSync(join(dir, 'gone.txt'));
    expect(await git.changedFiles(base)).toEqual(['new.txt', 'src/lol/a/a.cpp']);
    expect(await git.deletedFiles(base)).toEqual(['gone.txt']);
    expect([...(await git.sources()).keys()].sort()).toEqual([
      'bench/b.cpp',
      'src/lol/a/a.cpp',
      'src/lol/a/a.hpp',
    ]);
  });
});
