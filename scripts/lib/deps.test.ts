import { describe, expect, test } from 'bun:test';
import { edges, moduleOfSource, RULE, violations } from './deps';

describe('violations', () => {
  test('ui including agent breaks the rule', () => {
    const tree = new Map([
      ['src/lol/agent/loop.hpp', '#pragma once\n'],
      ['src/lol/ui/panel.cpp', '#include <vector>\n#include "lol/agent/loop.hpp"\n'],
    ]);
    expect(violations(tree)).toEqual([
      'src/lol/ui/panel.cpp:2: ui → agent (src/lol/agent/loop.hpp): ui may not include agent (docs/idea/12-architecture.md)',
    ]);
  });

  test('a relative include across modules is an edge too', () => {
    const tree = new Map([
      ['src/lol/net/http.hpp', '#pragma once\n'],
      ['src/lol/simd/scan.cpp', '#include "../net/http.hpp"\n'],
    ]);
    expect(violations(tree)).toHaveLength(1);
  });

  test('guards reach tools only through fs and walk', () => {
    const tree = new Map([
      ['src/lol/tools/fs.hpp', '#pragma once\n'],
      ['src/lol/tools/bash.hpp', '#pragma once\n'],
      ['src/lol/guards/a.cpp', '#include "lol/tools/fs.hpp"\n#include "lol/tools/bash.hpp"\n'],
    ]);
    const got = violations(tree);
    expect(got).toHaveLength(1);
    expect(got[0]).toContain('a.cpp:2: guards → tools');
    expect(got[0]).toContain('may include only');
  });

  test('the command line reaches tools only through near.hpp', () => {
    const tree = new Map([
      ['src/lol/tools/near.hpp', '#pragma once\n'],
      ['src/lol/tools/bash.hpp', '#pragma once\n'],
      ['src/lol/cli.cpp', '#include "lol/tools/near.hpp"\n#include "lol/tools/bash.hpp"\n'],
    ]);
    const got = violations(tree);
    expect(got).toHaveLength(1);
    expect(got[0]).toContain('cli.cpp:2: cli → tools');
    expect(got[0]).toContain('may include only src/lol/tools/near.hpp');
  });

  test('update reaches net and the leaves, not the store or the config', () => {
    const tree = new Map([
      ['src/lol/net/url.hpp', '#pragma once\n'],
      ['src/lol/store/kv.hpp', '#pragma once\n'],
      ['src/lol/update/a.cpp', '#include "lol/net/url.hpp"\n#include "lol/store/kv.hpp"\n'],
    ]);
    const got = violations(tree);
    expect(got).toHaveLength(1);
    expect(got[0]).toContain('a.cpp:2: update → store');
  });

  test('a module the rule does not name is refused, not waved through', () => {
    const tree = new Map([['src/lol/newmod/x.cpp', '#include "lol/net/http.hpp"\n']]);
    expect(violations(tree)[0]).toContain('module newmod is not in the dependency rule');
  });

  test('allowed edges, generated headers and same-module includes pass', () => {
    const tree = new Map([
      ['src/lol/net/http.hpp', '#pragma once\n#include "lol/simd/scan.hpp"\n'],
      ['src/lol/simd/scan.hpp', '#pragma once\n'],
      ['src/lol/provider/a.cpp', '#include "lol/net/http.hpp"\n#include "a.hpp"\n'],
      ['src/lol/provider/a.hpp', '#pragma once\n#include "lol/version.hpp"\n'],
      ['src/lol/app/run.cpp', '#include "lol/provider/a.hpp"\n#include "lol/cli.hpp"\n'],
      ['src/lol/cli.hpp', '#pragma once\n'],
      ['src/main.cpp', '#include "lol/app/run.hpp"\n'],
    ]);
    expect(violations(tree)).toEqual([]);
    expect(edges(tree).map((e) => `${e.from}>${e.to}`)).toEqual([
      'net>simd',
      'provider>net',
      'app>provider',
      'app>cli',
    ]);
  });
});

describe('the rule', () => {
  test('leaves use nothing but os; nothing below agent reaches ui or app', () => {
    expect(RULE['simd']).toEqual([]);
    expect(RULE['os']).toEqual([]);
    expect(RULE['proc']).toEqual(['os']);
    for (const [m, deps] of Object.entries(RULE)) {
      if (m !== 'app') expect(deps).not.toContain('ui');
      expect(deps).not.toContain('app');
    }
  });

  test('moduleOfSource', () => {
    expect(moduleOfSource('src/lol/cli.cpp')).toBe('cli');
    expect(moduleOfSource('src/lol/tools/fs.hpp')).toBe('tools');
    expect(moduleOfSource('src/main.cpp')).toBeUndefined();
    expect(moduleOfSource('tests/net_test.cpp')).toBeUndefined();
  });
});
