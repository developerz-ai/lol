// .claude/ and what is read beside it stay true about the tree: what they name in code is there,
// every area has an agent that owns it, the text that all agents share is one text, and what an
// agent always carries stays small.

import { describe, expect, test } from 'bun:test';
import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

const root = join(import.meta.dir, '../..');
const read = (path: string): string => readFileSync(join(root, path), 'utf8');
// One glob each: Bun's expands no braces that hold a slash, and would find the README alone.
const files = ['README.md', 'agents/*.md', 'commands/*.md', 'skills/*/*.md'].flatMap((glob) => [
  ...new Bun.Glob(`.claude/${glob}`).scanSync({ cwd: root, dot: true }),
]);
const agents = files.filter((f) => f.includes('/agents/'));
const beside = ['CLAUDE.md', '.dz/maintainer/reviewer.md'];

const TOP =
  /^(?:\.claude|\.dz|\.github|bench|bin|ci|cmake|docs|evals|prompts|scripts|site|skills|src|tests|vcpkg-ports|web)\//;
/** Of what is not in the tree: an example's placeholder, made by a build or a run, or there only
 * between two releases. */
const NOT_A_FILE = /[<>$…]|\.\.\.|^site\/dist\/|^\.claude\/worktrees\/|^docs\/changelog\/next\.md$/;

/** In web/CLAUDE.md a path starts at web/; the files at its top stand bare. */
const WEB_TOP =
  /^(?:(?:\.\.|\.claude|apps|bin|docker|guards|packages|types)\/|\.[a-z][\w.-]*$|x\.[a-z]+\.json$)/;

/** The repo paths a text names in backticks, globs too, without a line number. */
function named(markdown: string, top = TOP): string[] {
  const words = [...markdown.matchAll(/`([^`\n]+)`/g)].flatMap((m) => (m[1] ?? '').split(/\s+/));
  return [
    ...new Set(
      words
        .map((w) => w.replace(/[.,;:)]+$/, '').replace(/:\d+(-\d+)?$/, ''))
        .filter((w) => top.test(w) && !NOT_A_FILE.test(w)),
    ),
  ];
}

const there = (path: string, base = root): boolean =>
  /[*{]/.test(path)
    ? !new Bun.Glob(path).scanSync({ cwd: base, dot: true }).next().done
    : existsSync(join(base, path));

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

  test.each([...files, ...beside])('%s names only what is there', (file) => {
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
    const writers = agents.filter((f) => !f.endsWith('/cpp-reviewer.md'));
    const identity = (f: string): string =>
      /^## Identity\n[\s\S]*?(?=^## )/m.exec(read(f))?.[0] ?? '';
    expect(identity(writers[0] ?? '')).toContain('bin/check --syntax');
    expect(writers.filter((f) => identity(f) !== identity(writers[0] ?? ''))).toEqual([]);
  });

  test('every module and tool directory is in the Area of an agent', () => {
    const owned = agents.map((f) => /^## Area\n(.*)$/m.exec(read(f))?.[1] ?? '').join('\n');
    const modules = readdirSync(join(root, 'src/lol'), { withFileTypes: true })
      .filter((d) => d.isDirectory())
      .map((d) => `src/lol/${d.name}/`);
    expect(modules.length).toBeGreaterThan(10);
    const tools = 'bench bin ci cmake evals prompts scripts site skills vcpkg-ports web';
    const areas = [...modules, ...tools.split(' ').map((d) => `${d}/`)];
    // All of it (`web/**`) or a list (`ci/{a,b}.sh`): `web/` alone may be the tools' web/.
    const has = (dir: string): boolean => ['**', '{'].some((x) => owned.includes(`\`${dir}${x}`));
    expect(areas.filter((dir) => !has(dir))).toEqual([]);
  });

  test('what is always read stays small', () => {
    const size = (text: string): number => Buffer.byteLength(text);
    const described = files.map((f) => /^description: .*$/m.exec(read(f))?.[0] ?? '');
    // In every request of every agent; in every session; before every commit.
    expect(size(read('CLAUDE.md'))).toBeLessThanOrEqual(7000);
    expect(size(described.join(''))).toBeLessThanOrEqual(4700);
    expect(size(read('.claude/skills/verify-change/SKILL.md'))).toBeLessThanOrEqual(4000);
    // developerz.ai cuts it there.
    expect(read('.dz/maintainer/reviewer.md').length).toBeLessThan(12_000);
  });
});

// Written by the framework's scaffold, and the app's own since: nothing else holds it to this app.
describe('web/CLAUDE.md', () => {
  const text = read('web/CLAUDE.md');
  const web = join(root, 'web');

  test('a path from web/ is found, bare at its top too, and code is none', () => {
    const md =
      'See `apps/web/no.ts`, `../bin/no`, `.bun-version`, `x.a.json`, not `.all()` or `app/x`.';
    expect(named(md, WEB_TOP)).toEqual(['apps/web/no.ts', '../bin/no', '.bun-version', 'x.a.json']);
  });

  test('it names only what is there', () => {
    expect(named(text, WEB_TOP).length).toBeGreaterThan(10);
    expect(named(text, WEB_TOP).filter((p) => !there(p, web))).toEqual([]);
  });

  test('it names only packages that are installed', () => {
    const { dependencies, devDependencies } = JSON.parse(read('web/package.json'));
    const packages = new Set(text.match(/@ultimat3\/[a-z][a-z0-9-]*/g));
    expect(packages.size).toBeGreaterThan(2);
    const installed = { ...dependencies, ...devDependencies };
    expect([...packages].filter((p) => !(p in installed))).toEqual([]);
  });
});
