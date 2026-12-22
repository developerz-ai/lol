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

async function commit(subject: string, body: string): Promise<void> {
  await git('commit', '-q', '--allow-empty', '-m', subject, '-m', body);
}

async function notes(tag: string): Promise<string> {
  const r = await run(['sh', script, tag], { cwd: scratch, env });
  if (r.code !== 0) throw new Error(`release-notes.sh ${tag}: ${r.stderr}`);
  return r.stdout;
}

const FOR_USER = '## What changes for a user';

// As GitHub writes a squash: the PR's body, wrapped at 72 columns.
const SQUASH = `The whole plan in one PR.

## What a user gets
- **Any text works**: one check at the encoder; a bad stored row is
repaired on resume.
- Faster.
  - Nested, and wrapped
as well.

### Shell
A command ends with lol.

\`\`\`sh
lol -c
# goes on
\`\`\`

Measured on a quiet machine:

| before | after |
|---|---|

## Proof
- 2,657 tests

Co-authored-by: t <t@example.com>`;

// Fences of each kind: only their own character, as long and alone on its line, ends them.
const FENCES = `~~~~md
${FOR_USER}
- an example, not the section
~~~~

${FOR_USER}
Run it.

~~~sh
# setup
\`\`\`
~~~ not the end
## neither
~~~~

\`\`\`\`md
\`\`\`
# inside
\`\`\`\`

\`\`\`lol -c\`\`\` goes on.

## Proof
- none`;

beforeAll(async () => {
  await git('init', '-q', '-b', 'main');
  await release('v0.1.0', 'feat: first');
  await release('v0.2.0-rc.1', 'feat(ui): panel');
  await release('v0.2.0-rc.2', 'fix(net): retry');
  await release('v0.2.0', 'docs: words', 'perf: faster');
  await release('v0.2.1', 'fix: small');
  await commit('feat(cli): new flag', 'BREAKING CHANGE: --old is gone');
  await release('v1.0.0', 'feat!: drop the old config', 'ci: faster legs', 'feat: shiny');
  await commit('v1.1: rock solid, one PR (#140)', SQUASH);
  await release(
    'v1.1.0',
    'chore: move files (#138)',
    'docs(plans): findings (#139)',
    'feat(scripts): bin/thing',
    'feat(scripts,tools): both',
    'Bump the tool',
    'Revert "feat: shiny"',
  );
  await release('v1.1.1', 'revert!: restore the old config format', 'revert: a small one');
  for (const n of [1, 2, 3, 4]) await commit(`feat: thing ${n}`, `${FOR_USER}\n- detail ${n}`);
  await release('v1.2.0', 'Something else');
  await commit('feat: tildes', FENCES);
  await release('v1.2.1', 'fix: after it');
  await commit('feat: never closed', `${FOR_USER}\n- run\n  ~~~~sh\n  lol\n  ~~~`);
  await release('v1.2.2', 'fix: after that');
  await commit('feat: shown as code', `Type this:\n\n    ~~~\n\n${FOR_USER}\n- Upgrade first`);
  await release('v1.2.3', 'fix: the last one');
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
  expect(text).toContain('## Under the hood\n\n* words');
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
  expect(text).toContain('## Under the hood\n\n* faster legs');
});

test('a new major covers the whole line before it, from its first release', async () => {
  const text = await notes('v1.0.0');
  expect(text).toContain('* small');
  expect(text).toContain('* ui: panel');
  expect(text).not.toContain('* first');
  expect(text).toContain('compare/v0.1.0...v1.0.0');
});

test('a PR says in its own words what changed for a user, unwrapped, without its proof', async () => {
  const text = await notes('v1.1.0');
  expect(text).toStartWith(`## What changed for you

### v1.1: rock solid, one PR (#140)

- **Any text works**: one check at the encoder; a bad stored row is repaired on resume.
- Faster.
  - Nested, and wrapped as well.

#### Shell
A command ends with lol.

\`\`\`sh
lol -c
# goes on
\`\`\`

`);
  expect(text).not.toContain('Measured');
  expect(text).not.toContain('2,657');
  expect(text.match(/rock solid/g)?.length).toBe(1);
});

test('no subject is left out: without a type it is listed, work on lol itself comes last', async () => {
  const text = await notes('v1.1.0');
  expect(text).toContain('## Features\n\n* scripts,tools: both\n');
  expect(text).toContain('## Other changes\n\n* Revert "feat: shiny"\n* Bump the tool\n');
  expect(text).toContain(
    '## Under the hood\n\n* scripts: bin/thing\n* plans: findings (#139)\n* move files (#138)\n\n## Install',
  );
});

test('with more than 3 such PRs each is one line: the lists stay readable', async () => {
  const text = await notes('v1.2.0');
  expect(text).toContain('## Features\n\n* thing 4\n* thing 3\n* thing 2\n* thing 1\n');
  expect(text).not.toContain('detail');
  expect(text).not.toContain('What changed for you');
  expect(text).toContain('## Other changes\n\n* Something else\n');
});

test('a breaking subject is Breaking whatever its type', async () => {
  const text = await notes('v1.1.1');
  expect(text).toStartWith('## Breaking\n\n* revert!: restore the old config format\n');
  expect(text).toContain('## Other changes\n\n* revert: a small one\n');
});

test('a code block of the section ends where Markdown ends it, whatever fence it has', async () => {
  const text = await notes('v1.2.1');
  expect(text).toStartWith(`## What changed for you

### tildes

Run it.

~~~sh
# setup
\`\`\`
~~~ not the end
## neither
~~~~

\`\`\`\`md
\`\`\`
# inside
\`\`\`\`

## Fixes

* after it
`);
});

test('a fence four spaces in is code itself and opens nothing', async () => {
  expect(await notes('v1.2.3')).toContain('- Upgrade first');
});

test('a code block the PR never closed does not swallow the rest of the notes', async () => {
  const text = await notes('v1.2.2');
  expect(text).toContain('\n  ~~~~sh\n  lol\n  ~~~\n  ~~~~\n\n## Fixes\n\n* after that\n');
});
