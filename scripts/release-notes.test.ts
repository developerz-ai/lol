// ci/release-notes.sh over a scratch repo: a tag's notes are its version's file in docs/changelog/,
// and what they tell a reader to run.

import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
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

/** Tags a commit; with `text`, that is what its version's file says. */
async function release(tag: string, text?: string): Promise<void> {
  const version = tag.slice(1).replace(/-.*/, '');
  if (text !== undefined)
    writeFileSync(
      join(scratch, `docs/changelog/${version}.md`),
      `# ${version}\n\n2027-01-02\n\n${text}`,
    );
  await git('add', '.');
  await git('commit', '-q', '--allow-empty', '-m', tag);
  await git('tag', '-a', tag, '-m', tag);
}

const graded = (tag: string) => run(['sh', script, tag], { cwd: scratch, env });

async function notes(tag: string): Promise<string> {
  const r = await graded(tag);
  if (r.code !== 0) throw new Error(`release-notes.sh ${tag}: ${r.stderr}`);
  return r.stdout;
}

beforeAll(async () => {
  mkdirSync(join(scratch, 'docs/changelog'), { recursive: true });
  await git('init', '-q', '-b', 'main');
  await release('v0.1.0', 'The first.\n');
  await release('v0.2.0-rc.1', 'A panel.\n');
  await release('v0.2.0-rc.2');
  await release(
    'v0.2.0',
    `Your config is kept.

- **A panel** ([how](../guide/start.md#panel), [why](../decisions/001-x.md)), new since
  [0.1.0](0.1.0.md) and [asked for](https://a.example/b.md).

## Shell
\`\`\`sh
lol -c
\`\`\`
`,
  );
  await release('v0.2.1');
  writeFileSync(join(scratch, 'docs/changelog/0.2.1.md'), '# 0.2.1\n\n2027-01-02\n\nToo late.\n');
});
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

test('an unknown tag fails instead of printing empty notes', async () => {
  expect(await graded('v9.9.9')).toMatchObject({ code: 1, stdout: '' });
});

test('a tag that would be shell syntax in the install line is refused', async () => {
  const tag = 'v0.3.0-rc.1;id';
  await git('tag', tag);
  const r = await graded(tag);
  await git('tag', '-d', tag);
  expect(r).toMatchObject({ code: 1, stdout: '' });
});

test('a tag without its file is red, and one line says what to write', async () => {
  const r = await graded('v0.2.1'); // written, but not in the commit that is tagged
  expect(r).toMatchObject({ code: 1, stdout: '' });
  expect(r.stderr).toStartWith('release-notes: v0.2.1 has no docs/changelog/0.2.1.md: write what');
  expect(r.stderr.trim()).not.toContain('\n');
});

test('the notes open with the text of the file; its links work from a release', async () => {
  const docs = 'https://github.com/developerz-ai/lol/blob/v0.2.0/docs';
  expect(await notes('v0.2.0')).toStartWith(`Your config is kept.

- **A panel** ([how](${docs}/guide/start.md#panel), [why](${docs}/decisions/001-x.md)), new since
  [0.1.0](${docs}/changelog/0.1.0.md) and [asked for](https://a.example/b.md).

## Shell
\`\`\`sh
lol -c
\`\`\`

## Install
`);
});

test('a release links every commit since the last release, its candidates included', async () => {
  const text = await notes('v0.2.0');
  expect(text).toContain('compare/v0.1.0...v0.2.0');
  expect(text).toContain('install.sh | sh ');
});

test('a candidate has the text of its version, and pins its install line', async () => {
  const text = await notes('v0.2.0-rc.2');
  expect(text).toStartWith('A panel.\n');
  expect(text).toContain('compare/v0.2.0-rc.1...v0.2.0-rc.2');
  expect(text).toContain('install.sh | LOL_VERSION=v0.2.0-rc.2 sh ');
  expect(text).toContain('lol update --pre');
});

test('the first release has no commits to link', async () => {
  const text = await notes('v0.1.0');
  expect(text).toStartWith('The first.\n');
  expect(text).not.toContain('compare/');
});
