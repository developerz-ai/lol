// ci/release-notes.sh over a scratch repo: which commits a tag's notes cover, and what they tell
// a reader to run.

import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';

const script = join(import.meta.dir, '..', 'ci', 'release-notes.sh');
const scratch = mkdtempSync(join(tmpdir(), 'lol-release-notes-'));
const env = {
  // run() adds to the inherited environment: undefined removes the caller's GIT_DIR and friends,
  // which would aim the fixture's commits and tags at the caller's repo.
  ...Object.fromEntries(
    Object.keys(process.env)
      .filter((name) => name.startsWith('GIT_'))
      .map((name) => [name, undefined]),
  ),
  GIT_CONFIG_GLOBAL: '/dev/null',
  GIT_AUTHOR_NAME: 't',
  GIT_AUTHOR_EMAIL: 't@example.com',
  GIT_COMMITTER_NAME: 't',
  GIT_COMMITTER_EMAIL: 't@example.com',
};

async function git(...args: string[]): Promise<void> {
  const r = await run(['git', ...args], { cwd: scratch, env });
  if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
}

async function release(tag: string, ...subjects: string[]): Promise<void> {
  for (const subject of subjects) await git('commit', '-q', '--allow-empty', '-m', subject);
  await git('tag', '-a', tag, '-m', tag);
}

async function notes(tag: string): Promise<string> {
  const r = await run(['sh', script, tag], { cwd: scratch, env });
  if (r.code !== 0) throw new Error(`release-notes.sh ${tag}: ${r.stderr}`);
  return r.stdout;
}

beforeAll(async () => {
  await git('init', '-q', '-b', 'main');
  await release('v0.1.0', 'feat: first');
  await release('v0.2.0-rc.1', 'feat(ui): panel');
  await release('v0.2.0-rc.2', 'fix(net): retry');
  await release('v0.2.0', 'docs: words', 'perf: faster');
  await release('v0.2.1', 'fix: small');
  await git(
    'commit',
    '-q',
    '--allow-empty',
    '-m',
    'feat(cli): new flag',
    '-m',
    'BREAKING CHANGE: --old is gone',
  );
  await release('v1.0.0', 'feat!: drop the old config', 'ci: faster legs', 'feat: shiny');
});
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

test('an unknown tag fails instead of printing empty notes', async () => {
  expect((await run(['sh', script, 'v9.9.9'], { cwd: scratch, env })).code).not.toBe(0);
});

test('a tag that would be shell syntax in the install line is refused', async () => {
  const tag = 'v0.3.0-rc.1;id';
  await git('tag', tag);
  const r = await run(['sh', script, tag], { cwd: scratch, env });
  await git('tag', '-d', tag);
  expect(r.code).toBe(1);
  expect(r.stdout).toBe('');
});

test('a release covers everything since the last release, its candidates included', async () => {
  const text = await notes('v0.2.0');
  expect(text).toContain('* ui: panel');
  expect(text).toContain('* net: retry');
  expect(text).toContain('* faster');
  expect(text).not.toContain('* first');
  expect(text).toContain('## Docs\n\n* words');
  expect(text).toContain('compare/v0.1.0...v0.2.0');
  expect(text).toContain('install.sh | sh ');
});

test('a pre-release covers what is new since the candidate before it, and pins its install line', async () => {
  const text = await notes('v0.2.0-rc.2');
  expect(text).toContain('* net: retry');
  expect(text).not.toContain('panel');
  expect(text).toContain('compare/v0.2.0-rc.1...v0.2.0-rc.2');
  expect(text).toContain('install.sh | LOL_VERSION=v0.2.0-rc.2 sh ');
  expect(text).toContain('lol update --pre');
});

test('the first release has no changelog link', async () => {
  const text = await notes('v0.1.0');
  expect(text).toContain('* first');
  expect(text).not.toContain('Full changelog');
});

test('Breaking comes first, from a ! or a BREAKING CHANGE footer, and lists a commit once', async () => {
  const text = await notes('v1.0.0');
  expect(text.indexOf('## Breaking')).toBe(0);
  const breaking = text.split('## Features')[0] ?? '';
  expect(breaking).toContain('* drop the old config');
  expect(breaking).toContain('* cli: new flag');
  expect(text.match(/new flag/g)?.length).toBe(1);
  expect(text).toContain('## Features\n\n* shiny');
  expect(text).toContain('## Other\n\n* faster legs');
});

test('a new major covers the whole line before it, from its first release', async () => {
  const text = await notes('v1.0.0');
  expect(text).toContain('* small');
  expect(text).toContain('* ui: panel');
  expect(text).not.toContain('* first');
  expect(text).toContain('compare/v0.1.0...v1.0.0');
});
