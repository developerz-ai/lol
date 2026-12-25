import { describe, expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join, posix } from 'node:path';
import { ciScope, gateFiles, kindOf, matrixJson, TIDY_FILES_PER_LEG, tidyLegs } from './ci-scope';
import { WEB_GATE_FILES, WEB_READS } from './web';
import { parseLegs } from './workflow';

const root = join(import.meta.dir, '..', '..');
const read = (p: string): string | undefined => {
  try {
    return readFileSync(join(root, p), 'utf8');
  } catch {
    return undefined;
  }
};
const legs = parseLegs(read('.github/workflows/ci.yml') ?? '');
const gate = gateFiles(read);
const sources = new Map([
  ['src/lol/net/a.hpp', '#pragma once\n'],
  ['src/lol/net/a.cpp', '#include "lol/net/a.hpp"\n'],
  ['tests/net_test.cpp', '#include "lol/net/a.hpp"\n'],
]);
const scope = (changed: readonly string[] | undefined, event = 'pull_request', deleted = []) =>
  ciScope(legs, { event, changed, deleted, sources, gate });
const running = (changed: readonly string[] | undefined, event?: string): string[] =>
  scope(changed, event)
    .legs.filter((c) => c.runs)
    .map((c) => (c.leg.name.startsWith('tidy') ? `${c.leg.name}@${c.leg.shard}` : c.leg.name));

/** What a code change runs; the nightly adds the legs marked so in ci.yml. */
const every = ['gcc-14', 'clang-19', 'bench', 'tsan'];
const nightly = ['gcc-14', 'gcc-14-e2e', 'clang-19', 'bench', 'tsan'];
const everyTidy = Array.from({ length: 8 }, (_, k) => `tidy-${k + 1}@${k + 1}/8`);

describe('path → legs', () => {
  test('the workflow has the legs this table assumes', () => {
    expect(legs.map((l) => l.name)).toEqual([
      ...nightly,
      ...everyTidy.map((l) => l.replace(/@.*/, '')),
    ]);
    expect(legs.filter((l) => l.nightly).map((l) => l.name)).toEqual(['gcc-14-e2e']);
  });

  test('a Markdown-only change runs no leg: the lint job grades it', () => {
    for (const f of [
      'README.md',
      'CLAUDE.md',
      'SECURITY.md',
      'docs/idea/12-architecture.md',
      '.claude/agents/x.md',
      '.dz/maintainer/reviewer.md',
    ])
      expect(running([f])).toEqual([]);
  });

  // Failure first: a later push that broke a script of docs/guide/recipes.md, or the tool table
  // the C++ is held against, ran no leg and was green.
  test('what a C++ test or the build opens outside tests/ is no prose and no script', () => {
    const files = Bun.spawnSync(['git', 'ls-files', 'tests', 'cmake', 'CMakeLists.txt'], {
      cwd: root,
    });
    const opened = new Set<string>();
    for (const f of files.stdout.toString().split('\n')) {
      if (!/\.(cpp|hpp|cmake)$|CMakeLists\.txt$/.test(f)) continue;
      const text = read(f) ?? '';
      // path(LOL_SOURCE_DIR) / "docs" / "x.md", repo_root() / "docs" / "x.md"
      for (const m of text.matchAll(/(?:LOL_SOURCE_DIR[)}]|repo_root\(\))((?:\s*\/\s*"[^"]+")+)/g))
        opened.add([...(m[1] ?? '').matchAll(/"([^"]+)"/g)].map((p) => p[1]).join('/'));
      // LOL_E2E_FIXTURES "/../../../docs/x.md", ${CMAKE_CURRENT_LIST_DIR}/../ci/x
      for (const m of text.matchAll(/\/(?:\.\.\/)+((?:docs|ci|bin|scripts|site)\/[\w./-]+)/g))
        opened.add(m[1] ?? '');
    }
    for (const f of [
      'docs/tool-inventory.md',
      'docs/idea/15-contracts.md',
      'docs/guide/recipes.md',
      'ci/triplets',
    ])
      expect([...opened]).toContain(f);
    const isDir = (p: string): boolean => !/\.\w+$/.test(p);
    const unseen = [...opened].filter((p) =>
      ['prose', 'tooling'].includes(kindOf(isDir(p) ? `${p}/x` : p)),
    );
    expect(unseen).toEqual([]);
    expect(running(['docs/guide/recipes.md'])).toEqual(['gcc-14', 'clang-19', 'tsan']);
  });

  test('every script a build leg starts is part of the gate', () => {
    const { jobs } = Bun.YAML.parse(read('.github/workflows/ci.yml') ?? '') as {
      jobs: Record<string, { steps: { run?: string }[] }>;
    };
    const runs = ['build', 'macos'].flatMap(
      (job) => jobs[job]?.steps.map((s) => s.run ?? '') ?? [],
    );
    const started = runs.flatMap((run) =>
      [...run.matchAll(/(?:^|[\s(])((?:bin|ci|scripts)\/[\w.-]+)/g)].map((m) => m[1] ?? ''),
    );
    // bin/test is a wrapper: exec bun "$(dirname "$0")/../scripts/test.ts"
    const wrapped = started.flatMap((script) =>
      [...(read(script) ?? '').matchAll(/^exec bun .*\/(scripts\/[\w.-]+\.ts)/gm)].map(
        (m) => m[1] ?? '',
      ),
    );
    expect(started).toContain('bin/test');
    expect(wrapped).toContain('scripts/test.ts');
    expect([...started, ...wrapped].filter((script) => !gate.has(script))).toEqual([]);
  });

  test('prompts and skills are compiled in: they stay code', () => {
    expect(running(['prompts/system.md'])).toEqual(every);
    expect(running(['skills/x/SKILL.md'])).toEqual(every);
  });

  test("scripts outside the gate are the lint job's; the gate's own scripts run every leg", () => {
    expect(running(['scripts/pr-wait.ts', 'bin/pr-wait', 'package.json'])).toEqual([]);
    for (const f of [
      'scripts/check.ts',
      'scripts/lib/cmake.ts', // imported by check.ts
      'scripts/eval-tests.ts',
      'scripts/tidy.ts',
      'bin/tidy',
      'scripts/ci-scope.ts',
    ])
      expect({ f, legs: running([f]) }).toEqual({ f, legs: [...nightly, ...everyTidy] });
  });

  test('ci.yml defines every leg, so it runs every leg; other workflows, the action, ci/, site/ none', () => {
    expect(running(['.github/workflows/ci.yml'])).toEqual([...nightly, ...everyTidy]);
    for (const f of [
      '.github/workflows/release.yml',
      '.github/dependabot.yml',
      'action.yml',
      'ci/action.sh',
      'ci/build-musl.sh',
      'site/build.ts',
    ])
      expect({ f, legs: running([f]) }).toEqual({ f, legs: [] });
  });

  test('ci/apt-tools.sh installs every leg its tools: it runs every leg', () => {
    expect(running(['ci/apt-tools.sh'])).toEqual([...nightly, ...everyTidy]);
  });

  test('C++ tests only: no bench; their files are linted', () => {
    expect(running(['tests/net_test.cpp'])).toEqual(['gcc-14', 'clang-19', 'tsan', 'tidy-1@1/1']);
  });

  test('a header: every build leg, tidy over its includers in one leg', () => {
    expect(running(['src/lol/net/a.hpp'])).toEqual([...every, 'tidy-1@1/1']);
  });

  test('CMake reaches every translation unit: every tidy leg it needs', () => {
    expect(running(['CMakeLists.txt'])).toEqual([...every, 'tidy-1@1/1']); // 2 .cpp in this tree
  });

  test('web/ alone: its own legs, no C++ leg; C++ alone: no web leg; both: both', () => {
    for (const f of ['web/bun.lock', 'web/README.md', 'web/packages/relay/src/main.ts']) {
      expect({ f, legs: running([f]) }).toEqual({ f, legs: [] });
      expect(scope([f]).web).toEqual({ runs: true, why: `${f} can break it` });
    }
    expect(scope(['src/lol/net/a.cpp', 'tests/net_test.cpp', 'docs/idea/19-web.md']).web.runs).toBe(
      false,
    );
    const both = scope(['web/app.config.ts', 'src/lol/net/a.cpp']);
    expect(both.web.runs).toBe(true);
    expect(running(['web/app.config.ts', 'src/lol/net/a.cpp'])).toEqual([...every, 'tidy-1@1/1']);
    // A deleted file is a change too.
    const gone = { event: 'pull_request', changed: [], deleted: ['web/x.ts'], sources, gate };
    expect(ciScope(legs, gone).web.runs).toBe(true);
  });

  test('the scripts only the web legs start run no C++ leg; the ones both start run every leg', () => {
    for (const f of WEB_GATE_FILES) {
      expect({ f, there: read(f) !== undefined }).toEqual({ f, there: true });
      expect({ f, legs: running([f]) }).toEqual({ f, legs: [] });
      expect(scope([f]).web.runs).toBe(true);
    }
    for (const f of ['scripts/check.ts', '.github/workflows/ci.yml'])
      expect(scope([f]).web.runs).toBe(true);
    expect(scope(undefined).web.runs).toBe(true);
    expect(scope(['README.md'], 'schedule').web.runs).toBe(true);
    // Only bin/check's own import of them: no other script of a C++ leg reads one.
    const users = [...gate].filter(
      (f) => !WEB_GATE_FILES.has(f) && /from '\.\.?\/(lib\/)?web(-stage)?'/.test(read(f) ?? ''),
    );
    expect(users.sort()).toEqual(['scripts/check.ts', 'scripts/lib/ci-scope.ts']);
  });

  test('neither side reads the other: no path in the tests or CMake leads into web/, no import out of it', () => {
    const files = (...of: string[]): string[] =>
      Bun.spawnSync(['git', 'ls-files', '-co', '--exclude-standard', ...of], { cwd: root })
        .stdout.toString()
        .split('\n')
        .filter((f) => f !== '');
    const intoWeb =
      /(?:LOL_SOURCE_DIR[)}]|repo_root\(\))\s*\/\s*"web"|\.\.\/web\/|"web\/(?:apps|packages)\//;
    const cxx = files('src', 'tests', 'cmake', 'CMakeLists.txt').filter((f) =>
      intoWeb.test(read(f) ?? ''),
    );
    expect(cxx).toEqual([]);
    const out = files('web').filter((f) => {
      if (!/\.tsx?$/.test(f)) return false;
      const targets = [...(read(f) ?? '').matchAll(/(?:from|import)\s*\(?\s*'(\.\.?\/[^']+)'/g)];
      return targets.some((m) => !posix.join(posix.dirname(f), m[1] ?? '').startsWith('web/'));
    });
    expect(out).toEqual([]);
  });

  // Failure first: the drawings of the mark are made in web/ and kept in docs/assets, and a change
  // of one there turned a test of web/ red that no leg ran.
  test('a file outside web/ that its tests open runs the web legs, and no other picture does', () => {
    const opened = new Set<string>();
    const files = Bun.spawnSync(['git', 'ls-files', '-co', '--exclude-standard', 'web'], {
      cwd: root,
    });
    for (const f of files.stdout.toString().split('\n')) {
      if (!/\.tsx?$/.test(f)) continue;
      const text = read(f) ?? '';
      // const REPO = join(import.meta.dir, '../../../..'), then join(REPO, 'docs/x.svg')
      for (const [, name, up] of text.matchAll(
        /const (\w+) = join\(import\.meta\.dir, '([./]+)'\)/g,
      )) {
        const dir = posix.join(posix.dirname(f), up ?? '');
        if (dir.startsWith('web')) continue;
        for (const m of text.matchAll(new RegExp(`join\\(${name}, '([^']+)'\\)`, 'g')))
          opened.add(posix.join(dir, m[1] ?? ''));
      }
    }
    expect([...opened].filter((p) => !p.startsWith('web/')).sort()).toEqual([...WEB_READS].sort());
    for (const f of WEB_READS) {
      expect({ f, there: read(f) !== undefined }).toEqual({ f, there: true });
      expect({ f, legs: running([f]), web: scope([f]).web.runs }).toEqual({
        f,
        legs: [],
        web: true,
      });
    }
    expect(scope(['docs/assets/demo.svg']).web.runs).toBe(false);
  });

  test('a path nobody listed: every build leg (fails closed)', () => {
    expect(running(['some/new/thing.xyz'])).toEqual(every);
  });

  test('no base, the nightly, a run by hand: every leg, tidy in four', () => {
    expect(running(undefined)).toEqual([...nightly, ...everyTidy]);
    expect(running(['README.md'], 'schedule')).toEqual([...nightly, ...everyTidy]);
    expect(running(['README.md'], 'workflow_dispatch')).toEqual([...nightly, ...everyTidy]);
  });

  test('a code change leaves the nightly leg out, and --list says why', () => {
    const leg = scope(['src/lol/net/a.cpp']).legs.find((c) => c.leg.name === 'gcc-14-e2e');
    expect(leg?.runs).toBe(false);
    expect(leg?.why).toBe('the nightly and a run by hand only');
  });

  test('a skipped leg says why', () => {
    const bench = scope(['tests/net_test.cpp']).legs.find((c) => c.leg.name === 'bench');
    expect(bench?.why).toContain('only tests changed');
    expect(scope(['README.md']).why).toContain('lint only');
  });
});

test('tidy legs grow with the files to lint: 0, 5, 200', () => {
  expect(tidyLegs(0, 4)).toBe(0);
  expect(tidyLegs(5, 4)).toBe(1);
  expect(tidyLegs(TIDY_FILES_PER_LEG + 1, 4)).toBe(2);
  expect(tidyLegs(200, 4)).toBe(4);
});

test("the matrix JSON is CI's include list: args one string, shard always set", () => {
  const json = JSON.parse(matrixJson(scope(['tests/net_test.cpp']))) as Record<string, string>[];
  expect(json.map((l) => l['name'])).toEqual(['gcc-14', 'clang-19', 'tsan', 'tidy-1']);
  expect(json[0]).toEqual({
    name: 'gcc-14',
    cc: 'gcc-14',
    cxx: 'g++-14',
    args: '--only asan',
    shard: '1/1',
  });
  expect(json.at(-1)?.['shard']).toBe('1/1');
  expect(matrixJson(scope(['README.md']))).toBe('[]');
});

test('the gate closure follows imports from the entry points', () => {
  expect(gate.has('scripts/check.ts')).toBe(true);
  expect(gate.has('scripts/lib/cmake.ts')).toBe(true);
  expect(gate.has('scripts/lib/exit.ts')).toBe(true);
  expect(gate.has('scripts/pr-wait.ts')).toBe(false);
});
