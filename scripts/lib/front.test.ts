// The files a visitor meets first, and the guide, stay true: every link in them that points into this
// repo lands on a file, and on a heading that is there; the scripts CONTRIBUTING.md names exist;
// `lol bug` fills in fields the bug form has.

import { describe, expect, test } from 'bun:test';
import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

const root = join(import.meta.dir, '../..');
const read = (path: string) => readFileSync(join(root, path), 'utf8');
const FORMS = '.github/ISSUE_TEMPLATE';

/** The ids GitHub gives a page's headings: a repeated one gets -1, -2, … */
function headingIds(md: string): Set<string> {
  const ids = new Set<string>();
  const seen = new Map<string, number>();
  for (const [, text = ''] of md.replace(/^```[\s\S]*?^```/gm, '').matchAll(/^#{1,6} +(.+)$/gm)) {
    const id = text
      .trim()
      .toLowerCase()
      .replace(/\[([^\]]*)\]\([^)]*\)/g, '$1')
      .replace(/[^\p{L}\p{N}\p{M}_\- ]/gu, '')
      .replaceAll(' ', '-');
    const n = seen.get(id) ?? 0;
    seen.set(id, n + 1);
    ids.add(n === 0 ? id : `${id}-${n}`);
  }
  return ids;
}

/** The links of `text`, a file at `path`, that point into this repo and at nothing. */
function deadLinks(path: string, text: string): string[] {
  const links = [
    ...text.matchAll(/\]\(([^)\s]+)\)/g),
    ...text.matchAll(/\b(?:href|src|srcset)="([^"]+)"/g),
  ].map((m) => m[1] ?? '');
  return links.filter((link) => {
    const inRepo = link.match(
      /^https:\/\/github\.com\/developerz-ai\/lol\/(?:blob|tree)\/main\/(.*)/,
    )?.[1];
    if (inRepo === undefined && /^[a-z]+:/.test(link)) return false;
    const [file = '', id] = (inRepo ?? link).split('#');
    const target = inRepo !== undefined ? file : file === '' ? path : join(dirname(path), file);
    if (!existsSync(join(root, target))) return true;
    return id !== undefined && !headingIds(read(target)).has(id);
  });
}

describe('deadLinks', () => {
  test('finds a file and a heading that are not there, in markdown and HTML', () => {
    const md = `[a](nosuch.md) [b](LICENSE) [c](SECURITY.md#nosuch) <img src="docs/nosuch.svg">
[d](https://github.com/developerz-ai/lol/blob/main/nosuch.md) [e](https://example.com/nosuch)`;
    expect(deadLinks('README.md', md)).toEqual([
      'nosuch.md',
      'SECURITY.md#nosuch',
      'https://github.com/developerz-ai/lol/blob/main/nosuch.md',
      'docs/nosuch.svg',
    ]);
  });
  test("heading ids are GitHub's", () => {
    const md =
      '# A `b` & c\n\n## Stack (one pick)\n\n```\n# no heading\n```\n\n## Stack (one pick)\n';
    expect([...headingIds(md)]).toEqual(['a-b--c', 'stack-one-pick', 'stack-one-pick-1']);
  });
});

describe('the front page', () => {
  const files = [
    'README.md',
    'CONTRIBUTING.md',
    'CODE_OF_CONDUCT.md',
    'SECURITY.md',
    '.github/pull_request_template.md',
    'docs/idea/README.md',
    'docs/decisions/README.md',
    ...readdirSync(join(root, FORMS)).map((f) => `${FORMS}/${f}`),
    ...readdirSync(join(root, 'docs/guide')).map((f) => `docs/guide/${f}`),
  ];
  test.each(files)('%s: every link into the repo lands', (file) => {
    expect(deadLinks(file, read(file))).toEqual([]);
  });

  test('CONTRIBUTING.md names only scripts and files that exist', () => {
    const named = read('CONTRIBUTING.md').match(/\b(?:bin|src|tests)\/[\w./-]*\w/g) ?? [];
    expect(named).toContain('bin/setup');
    expect(named.filter((path) => !existsSync(join(root, path)))).toEqual([]);
  });

  test('the bug form has every field `lol bug` fills in', () => {
    const link = read('src/lol/app/bug_report.cpp').match(/"\{\}&title=\{\}[^"]*"/)?.[0] ?? '';
    const filled = [...link.matchAll(/&(\w+)=/g)].map((m) => m[1]).filter((id) => id !== 'title');
    expect(filled.length).toBeGreaterThan(0);
    const form = Bun.YAML.parse(read(`${FORMS}/bug.yml`)) as { body: { id?: string }[] };
    const ids = form.body.map((field) => field.id);
    expect(filled.filter((id) => !ids.includes(id))).toEqual([]);
  });
});
