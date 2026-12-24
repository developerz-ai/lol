import { describe, expect, test } from 'bun:test';
import { includers, isTooling, moduleOf } from './includes';

describe('moduleOf', () => {
  test('no module for what no ctest label covers', () => {
    expect(moduleOf('docs/idea/README.md')).toBeUndefined();
    expect(moduleOf('src/main.cpp')).toBeUndefined();
    expect(moduleOf('bin/check')).toBeUndefined();
  });

  test('module dirs, top-level files, tests and fakes', () => {
    expect(moduleOf('src/lol/store/db.cpp')).toBe('store');
    expect(moduleOf('src/lol/cli.hpp')).toBe('cli');
    expect(moduleOf('tests/net_client_test.cpp')).toBe('net');
    expect(moduleOf('tests/support/agent_fakes.hpp')).toBe('agent');
  });

  test('tooling is bin/, scripts/, ci/, the workflows, the action and the Bun manifests', () => {
    for (const f of ['ci/fuzz.sh', '.github/workflows/ci.yml', 'action.yml', 'bunfig.toml'])
      expect({ f, tooling: isTooling(f) }).toEqual({ f, tooling: true });
    expect(isTooling('citation.md')).toBe(false);
    expect(isTooling('bin/check')).toBe(true);
    expect(isTooling('scripts/lib/log.ts')).toBe(true);
    expect(isTooling('bun.lock')).toBe(true);
    expect(isTooling('src/main.cpp')).toBe(false);
  });
});

describe('includers', () => {
  const sources = new Map([
    ['src/lol/a/base.hpp', '#pragma once\n'],
    ['src/lol/a/mid.hpp', '#pragma once\n#include "lol/a/base.hpp"\n'],
    ['src/lol/a/a.cpp', '#include "lol/a/mid.hpp"\n'],
    ['src/lol/b/b.cpp', '#include "lol/b/b.hpp"\n'],
    ['src/lol/b/b.hpp', '#pragma once\n'],
    ['src/lol/b/up.cpp', '#include "../a/base.hpp"\n'],
    ['src/lol/b/rel.cpp', '  #  include "sibling.hpp"\n'],
    ['src/lol/b/sibling.hpp', '#pragma once\n'],
    ['tests/support/a_fakes.hpp', '#pragma once\n#include "lol/a/base.hpp"\n'],
    ['tests/a_test.cpp', '#include "support/a_fakes.hpp"\n#include <vector>\n'],
  ]);

  test('an unknown header reaches nothing', () => {
    expect(includers(['src/lol/zz.hpp'], sources)).toEqual([]);
  });

  test('a deep header reaches every .cpp through other headers, across ../', () => {
    expect(includers(['src/lol/a/base.hpp'], sources)).toEqual([
      'src/lol/a/a.cpp',
      'src/lol/b/up.cpp',
      'tests/a_test.cpp',
    ]);
  });

  test('a relative include next to the file; a .cpp is its own includer', () => {
    expect(includers(['src/lol/b/sibling.hpp'], sources)).toEqual(['src/lol/b/rel.cpp']);
    expect(includers(['src/lol/b/b.cpp'], sources)).toEqual(['src/lol/b/b.cpp']);
  });
});
