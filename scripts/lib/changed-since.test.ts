// changedSince on a real repository: main's squash merges, a branch of its own, and what no answer is.

import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { changedSince } from './changed-since';
import { run } from './exec';

let root = '';
const commits: Record<string, string> = {};

const git = async (args: readonly string[], at = ''): Promise<string> => {
  const who = { GIT_AUTHOR_NAME: 't', GIT_AUTHOR_EMAIL: 't@t' };
  const by = { GIT_COMMITTER_NAME: 't', GIT_COMMITTER_EMAIL: 't@t', GIT_COMMITTER_DATE: at };
  const r = await run(['git', ...args], { cwd: root, env: { ...who, ...by } });
  if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
  return r.stdout.trim();
};

const hour = (h: number): string => `2026-12-28T${String(h).padStart(2, '0')}:00:00Z`;

/** Commits `files` at that hour, under a name the tests know it by. */
const commit = async (name: string, h: number, files: Record<string, string>): Promise<void> => {
  for (const [file, text] of Object.entries(files)) {
    mkdirSync(dirname(join(root, file)), { recursive: true });
    writeFileSync(join(root, file), text);
  }
  await git(['add', '-A']);
  await git(['commit', '-qm', name], hour(h));
  commits[name] = await git(['rev-parse', 'HEAD']);
};

const cpp = (name: string, body = ''): string => `TEST_CASE("${name}", "[x]") {${body}}\n`;
const page = (body: string): string =>
  `describe('page', () => {\n  test('goes', () => ${body});\n  test('opens > whole', () => ${body});\n});\n`;

beforeAll(async () => {
  root = mkdtempSync(join(tmpdir(), 'changed-since-'));
  await git(['init', '-q', '-b', 'main']);
  await commit('first', 1, {
    'tests/a_test.cpp': cpp('a: mended later'),
    'tests/b_test.cpp': cpp('b: as it was'),
    'tests/c_test.cpp': cpp('c: in two files'),
    'tests/d_test.cpp': cpp('c: in two files'),
    'tests/e_test.cpp': 'TEST_CASE("e: broken "\n          "in two") {}\n',
    'src/a.cpp': '// "only: in a source"\n',
    'web/[id].test.ts': page('{}'),
    'web/i.test.ts': "test('whole', () => {});\n",
  });
  await git(['switch', '-qc', 'feat/own']);
  await commit('own', 2, { 'tests/a_test.cpp': cpp('a: mended later', ' own '), 'own.txt': '' });
  await git(['switch', '-q', 'main']);
  await commit('squash', 4, { 'tests/a_test.cpp': cpp('a: mended later', ' own '), 'own.txt': '' });
  await commit('fix', 6, {
    'tests/a_test.cpp': cpp('a: mended later', ' fixed '),
    'tests/c_test.cpp': cpp('c: in two files', ' changed '),
    'tests/e_test.cpp': 'TEST_CASE("e: broken "\n          "in two") { }\n',
    'src/a.cpp': '// "only: in a source" changed\n',
    'web/[id].test.ts': page('1'),
  });
  await git(['update-ref', 'refs/remotes/origin/main', 'HEAD']);
});

afterAll(() => rmSync(root, { recursive: true, force: true }));

const asked = (test: string, name: string, h: number): Promise<string | undefined> =>
  changedSince(run, root, { test, commit: commits[name] ?? name, at: hour(h) });
const short = (name: string): string => (commits[name] ?? '?').slice(0, 7);

test('no answer: a commit the clone lacks, no file or two with the name, a name in two pieces', async () => {
  expect(await asked('a: mended later', 'f'.repeat(40), 1)).toBeUndefined();
  expect(await asked('nowhere', 'first', 1)).toBeUndefined();
  expect(await asked('only: in a source', 'first', 1)).toBeUndefined();
  expect(await asked('c: in two files', 'first', 1)).toBeUndefined();
  expect(await asked('e: broken in two', 'first', 1)).toBeUndefined();
  // The end of a name is not the name.
  expect(await asked('mended later', 'first', 1)).toBeUndefined();
});

test('no mark: main has the file that failed, or changed it before the run', async () => {
  expect(await asked('b: as it was', 'first', 1)).toBeUndefined();
  expect(await asked('a: mended later', 'fix', 7)).toBeUndefined();
  // The branch's run was of a merge that had the fix, though its own head lacks it.
  expect(await asked('a: mended later', 'own', 7)).toBeUndefined();
});

test("a branch's own change that landed as another commit is no change to what failed", async () => {
  await git(['update-ref', 'refs/remotes/origin/main', commits['squash'] ?? '']);
  expect(await asked('a: mended later', 'own', 3)).toBeUndefined();
  await git(['update-ref', 'refs/remotes/origin/main', commits['fix'] ?? '']);
  expect(await asked('a: mended later', 'own', 3)).toBe(short('fix'));
});

test("the newest commit that changed the file since, also a path with brackets and Bun's names", async () => {
  expect(await asked('a: mended later', 'first', 1)).toBe(short('fix'));
  expect(await asked('page > goes', 'first', 1)).toBe(short('fix'));
  // One file has 'whole', another 'opens > whole': which one is meant is not known.
  expect(await asked('page > opens > whole', 'first', 1)).toBeUndefined();
});
