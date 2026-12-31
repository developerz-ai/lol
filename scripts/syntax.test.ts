import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';
import { fakeRunner } from './lib/fake-runner';
import {
  CI_GCC,
  ciClang,
  GNU_WARNINGS,
  installGcc,
  refusals,
  secondGcc,
  syntaxCommand,
  units,
} from './syntax';

let dir = '';
beforeAll(() => {
  dir = mkdtempSync(join(tmpdir(), 'lol-syntax-'));
});
afterAll(() => rmSync(dir, { recursive: true, force: true }));

/** A box with these compilers; a plain `g++` is of `plain`'s major. */
const box = (installed: readonly string[], plain = 0) => {
  const { run: runner } = fakeRunner(([cxx = '']) => ({
    stdout: `${/-(\d+)$/.exec(cxx)?.[1] ?? plain}\n`,
  }));
  const which = (name: string): string | null =>
    installed.includes(name) ? `/usr/bin/${name}` : null;
  return (cxx: string) => secondGcc(runner, cxx, which);
};

describe('which GCC reads the change a second time', () => {
  test("CI's own when it is here, else the older one, else a newer", async () => {
    expect(await box(['g++-13', 'g++-14', 'g++-16'])('g++-16')).toEqual({ cxx: 'g++-14' });
    expect(await box(['g++-13', 'g++-15', 'g++-16'])('g++-16')).toEqual({ cxx: 'g++-13' });
    expect(await box(['g++-15', 'g++-16'])('g++-16')).toEqual({ cxx: 'g++-15' });
  });

  test("none after a build with CI's GCC", async () => {
    expect(await box(['g++-13', 'g++-14'])('g++-14')).toEqual({});
  });

  test('a Clang build asks any GCC, one without a number in its name too', async () => {
    expect(await box(['g++-16'])('/usr/bin/clang++-19')).toEqual({ cxx: 'g++-16' });
    expect(await box(['g++'], 15)('clang++')).toEqual({ cxx: 'g++' });
    expect(await box(['g++', 'g++-16'], CI_GCC)('g++-16')).toEqual({ cxx: 'g++' });
  });

  test('no other GCC, or one too old for C++23: said, with the command that has the verdict', async () => {
    for (const b of [box(['g++-16']), box(['g++', 'g++-16'], 12), box(['g++', 'g++-16'], 16)]) {
      const { cxx, note } = await b('g++-16');
      expect(cxx).toBeUndefined();
      expect(note).toContain('built with g++-16 and no other GCC is here');
      expect(note).toContain('bin/ci gcc-14');
    }
  });
});

test("CI's Clang reads it too, where it is here; else that is said, with the package", () => {
  expect(ciClang((name) => name)).toEqual({ cxx: 'clang++-19' });
  const { cxx, note } = ciClang((name) => (name === 'clang++-19' ? null : name));
  expect(cxx).toBeUndefined();
  expect(note).toContain('no clang++-19 here (package clang-19)');
});

const entry = {
  directory: '/r/build/debug',
  file: '/r/src/lol/a.cpp',
  command:
    '/usr/bin/g++-16 -DX -I/r/src -Wshadow -fno-range-for-ext-temps -MD -MF a.d -o a.o -c /r/src/lol/a.cpp',
};

test("the build's own flags, without its outputs and what the compiler has no name for", () => {
  const argv = syntaxCommand('g++-13', 13, entry);
  expect(argv.slice(0, 3)).toEqual(['g++-13', '-fsyntax-only', '-Werror']);
  for (const flag of ['-DX', '-I/r/src', '-Wshadow', '/r/src/lol/a.cpp', '-idirafter'])
    expect(argv).toContain(flag);
  for (const flag of ['-o', 'a.o', 'a.d', '-c', '-fno-range-for-ext-temps'])
    expect(argv).not.toContain(flag);
  expect(syntaxCommand('g++-15', 15, entry)).toContain('-fno-range-for-ext-temps');
});

test("a Clang gets macOS's 64-bit types before the system's, and nothing that is GCC's alone", () => {
  const command = entry.command.replace('-Wshadow', '-Wshadow -Wno-mismatched-new-delete');
  const argv = syntaxCommand('clang++-19', undefined, { ...entry, command }, '/r/h.hpp');
  expect(argv.slice(0, 4)).toEqual([
    'clang++-19',
    '-fsyntax-only',
    '-Werror',
    '-Wno-unknown-warning-option', // -Wlogical-op and its like, which the build's flags have
  ]);
  expect(argv[argv.indexOf('-isystem') + 1]).toEndWith('scripts/stubs/macos');
  for (const flag of ['-DX', '-I/r/src', '-Wshadow', '-include', '/r/h.hpp'])
    expect(argv).toContain(flag);
  for (const flag of ['-fno-range-for-ext-temps', '-Wno-mismatched-new-delete', ...GNU_WARNINGS])
    expect(argv).not.toContain(flag);
  expect(syntaxCommand('g++-16', 16, entry).join(' ')).not.toContain('stubs/macos');
});

test("the GNU-only warnings are CMake's, for a build with Clang", () => {
  const cmake = readFileSync(join(import.meta.dir, '..', 'CMakeLists.txt'), 'utf8');
  const gnu = /\$<\$<CXX_COMPILER_ID:GNU>:(-W[^>]+)>/.exec(cmake)?.[1];
  expect(gnu?.split(' ')).toEqual(GNU_WARNINGS);
});

test('a header takes the flags of a source that reads it; one that nothing reads those of a neighbour', () => {
  const sources = new Map([
    ['src/lol/a.hpp', ''],
    ['src/lol/a.cpp', '#include "lol/a.hpp"\n'],
    ['src/lol/lone.hpp', ''],
  ]);
  const db = new Map([['src/lol/a.cpp', [entry]]]);
  const found = units(['src/lol/a.hpp', 'src/lol/a.cpp', 'src/lol/lone.hpp'], db, sources);
  expect(found.skipped).toEqual([]);
  expect(found.units.slice(0, 2)).toEqual([
    { file: 'src/lol/a.hpp', entry },
    { file: 'src/lol/a.cpp', entry },
  ]);
  const lone = found.units[2];
  expect(lone?.file).toBe('src/lol/lone.hpp');
  const argv = lone === undefined ? [] : syntaxCommand('g++-16', 16, lone.entry, '/r/h.hpp');
  expect(argv).toContain('-I/r/src');
  expect(argv.filter((a) => a.startsWith('/r/'))).toEqual(['/r/h.hpp']); // no source beside it
});

test("a file made since the last build is read on the nearest neighbour's flags", () => {
  const of = (file: string, flag: string): [string, (typeof entry)[]] => [
    file,
    [{ ...entry, file: `/r/${file}`, command: `g++ ${flag} -c /r/${file}` }],
  ];
  const db = new Map([
    of('src/lol/agent/run.cpp', '-Dagent'),
    of('src/lol/net/sse.cpp', '-Dnet'),
    of('src/main.cpp', '-Dtop'),
    of('tests/e2e/run_test.cpp', '-De2e'),
    of('tests/net_test.cpp', '-Dtests'),
  ]);
  const read = (file: string): string[] =>
    units([file], db, new Map()).units.flatMap((u) =>
      syntaxCommand('g++-16', 16, u.entry).slice(6, 8),
    );
  expect(read('src/lol/net/new.cpp')).toEqual(['-Dnet', '/r/src/lol/net/new.cpp']);
  expect(read('src/new.cpp')).toEqual(['-Dtop', '/r/src/new.cpp']);
  // A directory that has none in the build yet: the one that shares the most of its path.
  expect(read('src/lol/fresh/new.cpp')).toEqual(['-Dagent', '/r/src/lol/fresh/new.cpp']);
  expect(read('tests/newdir/new_test.cpp')).toEqual(['-Dtests', '/r/tests/newdir/new_test.cpp']);
  // Nothing below cmake/ is built, so nobody knows how it would be.
  expect(units(['cmake/pch.hpp', 'x.cpp'], db, new Map())).toEqual({
    units: [],
    skipped: ['cmake/pch.hpp', 'x.cpp'],
  });
});

test('the canary that Clang must refuse is not read by it: a change of it would be red for its purpose', () => {
  const root = join(import.meta.dir, '..');
  const canary = 'tests/canary/mismatch_static.cpp';
  const cmake = readFileSync(join(root, 'CMakeLists.txt'), 'utf8');
  expect(cmake).toContain(`lol_canary_mismatch_static EXCLUDE_FROM_ALL ${canary})`);
  const near = join(root, 'tests/near_test.cpp'); // whose flags it would be read on
  const db = [{ directory: root, file: near, command: `g++ -c ${near}` }];
  writeFileSync(join(dir, 'compile_commands.json'), JSON.stringify(db));
  const p = Bun.spawnSync(['bun', 'scripts/syntax.ts', 'clang++-19', dir, canary], { cwd: root });
  expect(p.stdout.toString()).toContain('clang++-19 passes 0 file(s)');
  expect(p.exitCode).toBe(0);
});

test('the line that installs a GCC: not the Clang a Mac builds with', () => {
  expect(installGcc('darwin')).toBe('brew install gcc@14');
  expect(installGcc('linux')).toBe('sudo apt-get install -y g++-14');
});

// The real compilers, on what only CI once refused.

/** What `cxx` says of a file with this text, compiled by GCC 16 until now. */
const refusedBy =
  (cxx: string, major?: number) =>
  async (name: string, text: string): Promise<string> => {
    const file = join(dir, name);
    writeFileSync(file, text);
    const source = join(dir, 'user.cpp');
    const command = `g++-16 -std=c++23 -Wall -Wextra -fno-range-for-ext-temps -c ${name.endsWith('.cpp') ? file : source}`;
    const unit = {
      file: name,
      entry: { directory: dir, file: name.endsWith('.cpp') ? file : source, command },
    };
    const [r] = await refusals(run, dir, { cxx, major }, [unit], 1);
    return r?.said ?? '';
  };

// Seconds on a busy box.
const slow = 120_000;

describe.skipIf(Bun.which('g++-13') === null)('GCC 13 stands in for 14', () => {
  const refused = refusedBy('g++-13', 13);
  const say = (args: string) => `#include <print>\nvoid say(int n) { std::println(${args}); }\n`;

  test(
    'a range-for over a member of a temporary',
    async () => {
      const said = await refused(
        'temporary.cpp',
        `#include <vector>
struct Box { std::vector<int> v; const std::vector<int>& items() const { return v; } };
Box make();
int sum() { int n = 0; for (int i : make().items()) n += i; return n; }
`,
      );
      expect(said).toContain('possibly dangling reference');
    },
    slow,
  );

  test(
    'a header that needs what its includers happen to include',
    async () => {
      expect(await refused('needs.hpp', '#pragma once\nstd::string name();\n')).toContain('std');
      expect(
        await refused('has.hpp', '#pragma once\n#include <string>\nstd::string name();\n'),
      ).toBe('');
    },
    slow,
  );

  test(
    '<print>, which its library lacks, is no finding',
    async () => {
      expect(await refused('print.cpp', say('stderr, "{} left", n'))).toBe('');
    },
    slow,
  );

  test(
    'a wrong format string is one',
    async () => {
      expect(await refused('print_bad.cpp', say('"{:s}", n'))).not.toBe('');
    },
    slow,
  );
});

describe.skipIf(Bun.which('clang++-19') === null)(
  "CI's Clang refuses what every GCC accepts",
  () => {
    const refused = refusedBy('clang++-19');

    // CHECK(std::tuple(...) == std::tuple(...)): Catch2 puts its own type and `<=` before the first.
    const compared = (right: string) => `#include <tuple>
struct Left {};
template <class T> bool operator<=(Left, const T&);
bool same() { return Left{} <= ${right}; }
`;
    test(
      'a tuple as the operand of a type that is none',
      async () => {
        expect(await refused('tuple.cpp', compared('std::tuple(1)'))).toContain('tuple_size<Left>');
        expect(await refused('pair.cpp', compared('1'))).toBe('');
      },
      slow,
    );

    const most = (max: string) => `#include <algorithm>
#include <cstdint>
std::size_t most(std::uint64_t a, std::size_t b) { return ${max}(a, b); }
`;
    test(
      'one type on Linux that is two on a Mac',
      async () => {
        expect(await refused('mixed.cpp', most('std::max'))).toContain(
          "no matching function for call to 'max'",
        );
        expect(await refused('said.cpp', most('std::max<std::uint64_t>'))).toBe('');
      },
      slow,
    );

    const printed = (format: string) => `#include <cinttypes>
#include <cstdio>
void say(std::uint64_t n) { std::printf(${format}, n); }
`;
    test(
      'the format of such a type, and not the one <cinttypes> gives',
      async () => {
        expect(await refused('format.cpp', printed('"%lu"'))).toContain('unsigned long long');
        expect(await refused('macro.cpp', printed('"%" PRIu64'))).toBe('');
      },
      slow,
    );
  },
);
