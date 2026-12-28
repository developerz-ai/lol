// .claude/ stays true about the tree: what its files name in code is there, and the text that all
// agents share is one text.

import { describe, expect, test } from 'bun:test';
import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

const root = join(import.meta.dir, '../..');
const read = (path: string): string => readFileSync(join(root, path), 'utf8');
// One glob each: Bun's expands no braces that hold a slash, and would find the README alone.
const files = ['README.md', 'agents/*.md', 'commands/*.md', 'skills/*/*.md'].flatMap((glob) => [
  ...new Bun.Glob(`.claude/${glob}`).scanSync({ cwd: root, dot: true }),
]);

const TOP =
  /^(?:\.claude|\.dz|\.github|bench|bin|ci|cmake|docs|evals|prompts|scripts|site|skills|src|tests|vcpkg-ports|web)\//;
/** Of what is not in the tree: an example's placeholder, or made by a build or a run. */
const NOT_A_FILE = /[<>$…]|\.\.\.|^site\/dist\/|^\.claude\/worktrees\//;

/** The repo paths a text names in backticks, globs too, without a line number. */
function named(markdown: string): string[] {
  const words = [...markdown.matchAll(/`([^`\n]+)`/g)].flatMap((m) => (m[1] ?? '').split(/\s+/));
  return [
    ...new Set(
      words
        .map((w) => w.replace(/[.,;:)]+$/, '').replace(/:\d+(-\d+)?$/, ''))
        .filter((w) => TOP.test(w) && !NOT_A_FILE.test(w)),
    ),
  ];
}

const there = (path: string): boolean =>
  /[*{]/.test(path)
    ? !new Bun.Glob(path).scanSync({ cwd: root, dot: true }).next().done
    : existsSync(join(root, path));

test('named() finds paths, globs and scripts, and leaves out examples', () => {
  const md =
    'Run `bin/nope --x` in `src/lol/net/**`, see `ci/a.sh:12`, not `docs/<slug>.md` or `x/y`.';
  expect(named(md)).toEqual(['bin/nope', 'src/lol/net/**', 'ci/a.sh']);
  expect([there('bin/nope'), there('src/lol/net/**'), there('scripts/lib/nope*')]).toEqual([
    false,
    true,
    false,
  ]);
});

describe('.claude/', () => {
  test('its files were found: none would let every check below pass', () => {
    expect(files.length).toBeGreaterThan(20);
  });

  test.each(files)('%s names only what is there', (file) => {
    const text = read(file);
    expect(named(text).filter((p) => !there(p))).toEqual([]);
    const links = [...text.matchAll(/\]\((\.\.?\/[^)#]+)/g)].map((m) => m[1] ?? '');
    expect(links.filter((l) => !existsSync(join(root, dirname(file), l)))).toEqual([]);
  });

  test('the README lists every agent and skill', () => {
    const readme = read('.claude/README.md');
    const names = [
      ...readdirSync(join(root, '.claude/agents')).map((f) => f.replace(/\.md$/, '')),
      ...readdirSync(join(root, '.claude/skills')),
    ];
    expect(names.length).toBeGreaterThan(10);
    expect(names.filter((n) => !readme.includes(n))).toEqual([]);
  });

  test('every agent that writes has the same Identity', () => {
    const agents = files.filter((f) => f.includes('/agents/') && !f.endsWith('/cpp-reviewer.md'));
    const identity = (f: string): string =>
      /^## Identity\n[\s\S]*?(?=^## )/m.exec(read(f))?.[0] ?? '';
    expect(identity(agents[0] ?? '')).toContain('bin/check --syntax');
    expect(agents.filter((f) => identity(f) !== identity(agents[0] ?? ''))).toEqual([]);
  });
});
