import { describe, expect, test } from 'bun:test';
import { readFileSync, statSync } from 'node:fs';
import { join, posix } from 'node:path';
import {
  ciScope,
  compiles,
  gateFiles,
  kindOf,
  legsJson,
  matrices,
  TIDY_FILES_PER_LEG,
  tidyLegs,
} from './ci-scope';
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
const every = ['gcc-14-1', 'gcc-14-2', 'clang-19-1', 'clang-19-2', 'clang-19-e2e', 'bench', 'tsan'];
const nightly = [...every.slice(0, 2), 'gcc-14-e2e', 'gcc-16-1', 'gcc-16-2', ...every.slice(2)];
const withoutBench = every.filter((name) => name !== 'bench');
const everyTidy = Array.from({ length: 8 }, (_, k) => `tidy-${k + 1}@${k + 1}/8`);

describe('path → legs', () => {
  test('the workflow has the legs this table assumes', () => {
    expect(legs.map((l) => l.name)).toEqual([
      ...nightly,
      ...everyTidy.map((l) => l.replace(/@.*/, '')),
    ]);
    expect(legs.filter((l) => l.nightly).map((l) => l.name)).toEqual([
      'gcc-14-e2e',
      'gcc-16-1',
      'gcc-16-2',
    ]);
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
      // ${CMAKE_SOURCE_DIR}/bench/kernels.json
      for (const m of text.matchAll(/\$\{CMAKE_SOURCE_DIR\}\/((?:bench|evals)\/[\w./-]+)/g))
        opened.add(m[1] ?? '');
    }
    for (const f of [
      'bench/kernels.json',
      'bench/kernels_selftest',
      'evals/judge.py',
      'evals/tool-selection/surface.json',
      'docs/tool-inventory.md',
      'docs/idea/15-contracts.md',
      'docs/guide/recipes.md',
      'ci/triplets',
    ])
      expect([...opened]).toContain(f);
    const isDir = (p: string): boolean =>
      statSync(join(root, p), { throwIfNoEntry: false })?.isDirectory() === true;
    const unseen = [...opened].filter((p) =>
      ['prose', 'tooling', 'bench'].includes(kindOf(isDir(p) ? `${p}/x` : p)),
    );
    expect(unseen).toEqual([]);
    expect(running(['docs/guide/recipes.md'])).toEqual(withoutBench);
  });

  // Failure first: the numbers of a release (bench/history.json) ran every leg, 9 minutes on two
  // releases in a row and 23 on another, and no program of those legs opens the file.
  test("the bench's own numbers and scripts run the bench leg alone", () => {
    for (const f of ['bench/history.json', 'bench/baseline.json', 'bench/run.sh', 'bench/selftest'])
      expect({ f, legs: running([f, 'README.md']) }).toEqual({ f, legs: ['bench'] });
    expect(running(['bench/history.json', 'tests/net_test.cpp'])).toEqual([...every, 'tidy-1@1/1']);
    for (const f of ['bench/kernels.json', 'bench/kernels_selftest', 'bench/harness.cpp'])
      expect({ f, legs: running([f]).slice(0, every.length) }).toEqual({ f, legs: every });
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
      expect({ f, legs: running([f]) }).toEqual({ f, legs: [...every, 'tidy-1@1/1'] });
  });

  // Failure first: eight machines were set up for 5 s of "no C++ in scope" each (run 51817731419).
  test('a change to the gate has as many tidy legs as files to lint, and one to prove they work', () => {
    const tidied = (changed: string[]): string[] =>
      running(changed).filter((name) => name.startsWith('tidy'));
    expect(tidied(['scripts/tidy.ts'])).toEqual(['tidy-1@1/1']);
    expect(scope(['scripts/tidy.ts']).why).toBe(
      'scripts/tidy.ts is part of the gate: every leg; tidy: 0 file(s), 1 leg(s)',
    );
    expect(tidied(['scripts/tidy.ts', 'src/lol/net/a.hpp'])).toEqual(['tidy-1@1/1']);
    const many = new Map(
      Array.from({ length: 2 * TIDY_FILES_PER_LEG }, (_, i) => [`src/lol/net/${i}.cpp`, '']),
    );
    const s = ciScope(legs, {
      event: 'pull_request',
      changed: ['scripts/tidy.ts', '.clang-tidy'],
      deleted: [],
      sources: many,
      gate,
    });
    const shards = s.legs.filter((c) => c.runs && c.leg.name.startsWith('tidy'));
    expect(shards.map((c) => c.leg.shard)).toEqual(['1/2', '2/2']);
  });

  test('ci.yml defines every leg, so it runs every leg; other workflows, the action, ci/, site/ none', () => {
    expect(running(['.github/workflows/ci.yml'])).toEqual([...every, 'tidy-1@1/1']);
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
    expect(running(['ci/apt-tools.sh'])).toEqual([...every, 'tidy-1@1/1']);
  });

  test('C++ tests only: no bench; their files are linted', () => {
    expect(running(['tests/net_test.cpp'])).toEqual([...withoutBench, 'tidy-1@1/1']);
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

  test('no base, the nightly, a run by hand: every leg, tidy in eight', () => {
    expect(running(undefined)).toEqual([...every, ...everyTidy]);
    expect(running(['README.md'], 'schedule')).toEqual([...nightly, ...everyTidy]);
    expect(running(['README.md'], 'workflow_dispatch')).toEqual([...nightly, ...everyTidy]);
  });

  // Failure first: a change to the gate waited for gcc-14-e2e, the longest leg of four runs in five.
  test('a pull request leaves the nightly legs out, one of the gate too, and --list says why', () => {
    for (const change of ['src/lol/net/a.cpp', 'scripts/check.ts'])
      for (const { leg, runs, why } of scope([change]).legs.filter((c) => c.leg.nightly))
        expect({ change, name: leg.name, runs, why }).toEqual({
          change,
          name: leg.name,
          runs: false,
          why: 'the nightly and a run by hand only',
        });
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

test("the matrix JSON is CI's include list: args one string, shard and part always set", () => {
  const shown = (changed: readonly string[]): string =>
    legsJson(matrices(scope(changed), { web: [], macos: [] }).legs);
  const json = JSON.parse(shown(['tests/net_test.cpp'])) as Record<string, string>[];
  expect(json.map((l) => l['name'])).toEqual([...withoutBench, 'tidy-1']);
  expect(json[0]).toEqual({
    name: 'gcc-14-1',
    cc: 'gcc-14',
    cxx: 'g++-14',
    args: '--only asan',
    shard: '1/1',
    part: '1/2',
  });
  expect(json.at(-1)).toMatchObject({ shard: '1/1', part: '1/1' });
  expect(shown(['README.md'])).toBe('[]');
});

test('what a compiler or clang-tidy reads has a cache to fill; numbers, prose and scripts have none', () => {
  for (const f of [
    'src/lol/net/a.cpp',
    'src/lol/net/a.hpp',
    'tests/net_test.cpp',
    'tests/support/net_fakes.hpp',
    'bench/kernels.cpp',
    'CMakeLists.txt',
    'CMakePresets.json',
    'cmake/speed.cmake',
    'vcpkg.json',
    'vcpkg-ports/isocline/portfile.cmake',
    'ci/triplets/x64-linux.cmake',
    'prompts/system.md', // compiled in
    'skills/x/SKILL.md',
    '.clang-tidy',
    'some/new/thing.xyz', // unknown: it might
  ])
    expect({ f, compiles: compiles(f) }).toEqual({ f, compiles: true });
  for (const f of [
    'README.md',
    'docs/guide/recipes.md', // a test reads it, no compiler does
    'bench/history.json',
    'bench/kernels.json',
    'evals/judge.py',
    'tests/fixtures/judge/x.json',
    'tests/e2e/fixtures/calc/a.py',
    'scripts/check.ts',
    '.github/workflows/ci.yml',
    'web/bun.lock',
  ])
    expect({ f, compiles: compiles(f) }).toEqual({ f, compiles: false });
});

test('the gate closure follows imports from the entry points', () => {
  expect(gate.has('scripts/check.ts')).toBe(true);
  expect(gate.has('scripts/lib/cmake.ts')).toBe(true);
  expect(gate.has('scripts/lib/exit.ts')).toBe(true);
  expect(gate.has('scripts/pr-wait.ts')).toBe(false);
});
