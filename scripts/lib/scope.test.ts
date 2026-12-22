import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { run } from './exec';
import { Git } from './git';
import { e2eScope, parseShard, shardOf, testScope, tidyScope, tidyScopeKind } from './scope';

const sources = new Map([
  ['src/lol/a/a.hpp', '#pragma once\n'],
  ['src/lol/a/a.cpp', '#include "lol/a/a.hpp"\n'],
  ['src/lol/b/b.cpp', '#include "lol/a/a.hpp"\n'],
  ['src/lol/c/c.cpp', '\n'],
  ['tests/c_test.cpp', '\n'],
]);
const all = ['src/lol/a/a.cpp', 'src/lol/b/b.cpp', 'src/lol/c/c.cpp', 'tests/c_test.cpp'];

describe('tidyScopeKind', () => {
  const main = 'refs/heads/main';
  test('a push to main tidies its merge, not the whole tree', () => {
    expect(tidyScopeKind({ GITHUB_EVENT_NAME: 'push' }, main)).toBe('changed');
  });
  test('the nightly and main outside CI tidy everything', () => {
    expect(tidyScopeKind({ GITHUB_EVENT_NAME: 'schedule' }, main)).toBe('all');
    expect(tidyScopeKind({}, main)).toBe('all');
  });
  test('a branch tidies its change; LOL_TIDY wins', () => {
    expect(tidyScopeKind({ GITHUB_EVENT_NAME: 'pull_request' }, 'refs/pull/9/merge')).toBe(
      'changed',
    );
    expect(tidyScopeKind({}, 'refs/heads/x')).toBe('changed');
    expect(tidyScopeKind({ LOL_TIDY: 'all' }, 'refs/heads/x')).toBe('all');
    expect(tidyScopeKind({ LOL_TIDY: 'changed', GITHUB_EVENT_NAME: 'schedule' }, main)).toBe(
      'changed',
    );
  });
});

describe('tidyScope', () => {
  test('a deleted .clang-tidy or a vcpkg-configuration change reaches every file', () => {
    expect(tidyScope({ scope: 'changed', changed: [], deleted: ['.clang-tidy'], sources })).toEqual(
      all,
    );
    // A nested config changes its directory's rules: every file again (there is no per-dir scope).
    expect(
      tidyScope({ scope: 'changed', changed: ['src/lol/net/.clang-tidy'], deleted: [], sources }),
    ).toEqual(all);
    expect(
      tidyScope({ scope: 'changed', changed: ['vcpkg-configuration.json'], deleted: [], sources }),
    ).toEqual(all);
    expect(
      tidyScope({ scope: 'changed', changed: ['cmake/pch.cmake'], deleted: [], sources }),
    ).toEqual(all);
  });

  test('no base, or main: every file', () => {
    expect(tidyScope({ scope: 'changed', changed: undefined, deleted: [], sources })).toEqual(all);
    expect(tidyScope({ scope: 'all', changed: [], deleted: [], sources })).toEqual(all);
  });

  test('a bench file is checked like any other', () => {
    expect(
      tidyScope({ scope: 'changed', changed: ['bench/harness.cpp'], deleted: [], sources }),
    ).toEqual(['bench/harness.cpp']);
  });

  test('a changed header reaches its includers only; docs reach nothing', () => {
    expect(
      tidyScope({ scope: 'changed', changed: ['src/lol/a/a.hpp'], deleted: [], sources }),
    ).toEqual(['src/lol/a/a.cpp', 'src/lol/b/b.cpp']);
    expect(tidyScope({ scope: 'changed', changed: ['docs/x.md'], deleted: [], sources })).toEqual(
      [],
    );
  });
});

describe('shards', () => {
  test('bad shards are refused', () => {
    expect(parseShard('0/4')).toBeUndefined();
    expect(parseShard('5/4')).toBeUndefined();
    expect(parseShard('x')).toBeUndefined();
  });

  test('every file in exactly one shard', () => {
    const files = Array.from({ length: 10 }, (_, i) => `f${i}`);
    const shards = [1, 2, 3, 4].map((k) => shardOf(files, k, 4));
    expect(shards.flat().sort()).toEqual([...files].sort());
    expect(parseShard('2/4')).toEqual([2, 4]);
  });

  test('a new file moves no other one: each shard keeps the cache it has', () => {
    const files = Array.from({ length: 40 }, (_, i) => `src/lol/m${i}.cpp`);
    for (const k of [1, 2, 3, 4]) {
      const grown = shardOf(['src/lol/a_new_one.cpp', ...files], k, 4);
      expect(grown.filter((f) => files.includes(f))).toEqual(shardOf(files, k, 4));
    }
  });

  test("no shard of this tree's sources is far over its share", async () => {
    const root = join(import.meta.dir, '../..');
    const files = await new Git(run, root).paths(['ls-files', '--', 'src/*.cpp', 'tests/*.cpp']);
    for (const k of [1, 2, 3, 4])
      expect(shardOf(files, k, 4).length).toBeLessThan((files.length / 4) * 1.25);
  });
});

describe('testScope', () => {
  test('src/main.cpp or CMake belongs to no module: every fast test', () => {
    expect(testScope(['src/main.cpp'], sources)).toEqual({
      kind: 'all',
      because: 'src/main.cpp belongs to no module',
    });
    expect(testScope(['CMakeLists.txt'], sources).kind).toBe('all');
    expect(testScope(['prompts/system.md'], sources).kind).toBe('all');
  });

  test('prose and tooling only: no ctest at all', () => {
    expect(
      testScope(['docs/idea/a.md', 'README.md', 'bin/check', 'scripts/x.ts'], sources),
    ).toEqual({ kind: 'none' });
  });

  test('deleting only a module source still tests that module', () => {
    expect(testScope([], sources, ['src/lol/store/db.cpp'])).toEqual({
      kind: 'labels',
      labels: ['store'],
    });
  });

  test("a header's includers bring their modules", () => {
    expect(testScope(['src/lol/a/a.hpp'], sources)).toEqual({ kind: 'labels', labels: ['a', 'b'] });
  });
});

describe('e2eScope', () => {
  test('a changed end-to-end test file is built and its cases run, not dropped', () => {
    expect(e2eScope(['tests/e2e/ask_test.cpp', 'src/lol/net/x.cpp'])).toEqual([
      'tests/e2e/ask_test.cpp',
    ]);
    // It is not "a file of no module" either: the fast tests stay as the rest of the change says.
    expect(testScope(['tests/e2e/ask_test.cpp'], sources)).toEqual({ kind: 'none' });
  });

  test('the e2e harness, fixtures or fake server: every e2e case', () => {
    for (const f of [
      'tests/e2e/support/runner.hpp',
      'tests/e2e/fixtures/x.jsonl',
      'tests/e2e/CMakeLists.txt',
      'tests/e2e/fake_mcp_server.cpp',
    ])
      expect(e2eScope([f])).toBe('all');
  });

  test('a deleted fixture or harness file: every e2e case; a deleted case file: nothing to run', () => {
    expect(e2eScope([], ['tests/e2e/fixtures/x.jsonl'])).toBe('all');
    expect(e2eScope([], ['tests/e2e/support/runner.hpp'])).toBe('all');
    expect(e2eScope(['tests/e2e/ask_test.cpp'], ['tests/e2e/gone_test.cpp'])).toEqual([
      'tests/e2e/ask_test.cpp',
    ]);
    expect(e2eScope([], ['tests/e2e/gone_test.cpp'])).toEqual([]);
  });

  test('nothing under tests/e2e: none', () => {
    expect(e2eScope(['src/lol/net/x.cpp', 'docs/a.md'])).toEqual([]);
  });
});
