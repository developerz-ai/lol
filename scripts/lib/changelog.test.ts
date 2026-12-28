// CHANGELOG.md is the index of docs/changelog/, one line and one file per version. A release's notes
// (ci/release-notes.sh) and the site's changelog are made from the files.

import { expect, test } from 'bun:test';
import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { run } from './exec';

const root = join(import.meta.dir, '../..');
const read = (path: string) => readFileSync(join(root, path), 'utf8');

const versions = readdirSync(join(root, 'docs/changelog'))
  .filter((file) => file !== 'next.md')
  .map((file) => file.replace(/\.md$/, ''))
  .sort((a, b) => Bun.semver.order(b, a));
const lines = read('CHANGELOG.md')
  .split('\n')
  .filter((line) => line.startsWith('- '));

const isDay = (text: string) =>
  /^\d{4}-\d\d-\d\d$/.test(text) && !Number.isNaN(Date.parse(text));

/** The day in a version's file, which is a title, that day and the text. */
function dayOf(version: string): string {
  const [title, blank, day = '', gap, ...text] = read(`docs/changelog/${version}.md`).split('\n');
  expect({ version, title, blank, gap, isDay: isDay(day) }).toEqual({
    version,
    title: `# ${version}`,
    blank: '',
    gap: '',
    isDay: true,
  });
  expect(text.join('').trim(), `${version}: what it changes`).not.toBe('');
  return day;
}

test('the index has a line for each file and no other, the newest version first', () => {
  expect(versions).toContain('1.0.0');
  const released = lines.filter((line) => !line.startsWith('- [Unreleased]'));
  const listed = released.map((line) => {
    const [, version = '', file = '', day = ''] =
      line.match(/^- \[(\d+\.\d+\.\d+)\]\(docs\/changelog\/(\S+)\.md\) · (\S+) · \S.*\.$/) ?? [];
    return { line, version, file, day };
  });
  expect(listed.map(({ version }) => version)).toEqual(versions);
  for (const { line, version, file, day } of listed)
    expect({ line, file, day }).toEqual({ line, file: version, day: dayOf(version) });
});

test('no version is older than the one below it', () => {
  const days = versions.map(dayOf);
  expect(days).toEqual([...days].sort().reverse());
});

test('what is not released yet is the top line while next.md is there, and only then', () => {
  const open = readdirSync(join(root, 'docs/changelog')).includes('next.md');
  const at = lines.flatMap((line, i) => (line.startsWith('- [Unreleased]') ? [i] : []));
  expect(at).toEqual(open ? [0] : []);
  if (open) expect(lines[0]).toMatch(/^- \[Unreleased\]\(docs\/changelog\/next\.md\) · \S.*\.$/);
});

const tags = (await run(['git', 'tag', '--list', 'v*'], { cwd: root })).stdout
  .split('\n')
  .filter((tag) => /^v[1-9]\d*\.\d+\.\d+$/.test(tag));

// A shallow checkout has no tags.
test.skipIf(tags.length === 0)('every version released since 1.0.0 has its file', () => {
  expect(tags.map((tag) => tag.slice(1)).filter((v) => !versions.includes(v))).toEqual([]);
});
