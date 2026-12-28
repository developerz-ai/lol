import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { CI_GCC, GNU_WARNINGS, refusals, secondGcc, syntaxCommand, units } from './gcc-syntax';
import { run } from './lib/exec';
import { fakeRunner } from './lib/fake-runner';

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

test("the GNU-only warnings are CMake's, for a build with Clang", () => {
  const cmake = readFileSync(join(import.meta.dir, '..', 'CMakeLists.txt'), 'utf8');
  const gnu = /\$<\$<CXX_COMPILER_ID:GNU>:(-W[^>]+)>/.exec(cmake)?.[1];
  expect(gnu?.split(' ')).toEqual(GNU_WARNINGS);
});

test('a header takes the flags of a source that reads it; one that nothing built reads is said', () => {
  const sources = new Map([
    ['src/lol/a.hpp', ''],
    ['src/lol/a.cpp', '#include "lol/a.hpp"\n'],
    ['src/lol/lone.hpp', ''],
  ]);
  const db = new Map([['src/lol/a.cpp', [entry]]]);
  expect(units(['src/lol/a.hpp', 'src/lol/a.cpp', 'src/lol/lone.hpp'], db, sources)).toEqual({
    units: [
      { file: 'src/lol/a.hpp', entry },
      { file: 'src/lol/a.cpp', entry },
    ],
    skipped: ['src/lol/lone.hpp'],
  });
});

test("a file made since the last build is read on a neighbour's flags; a canary is not", () => {
  const sources = new Map([
    ['src/lol/a.cpp', ''],
    ['src/lol/net/new.hpp', ''],
    ['src/lol/net/new.cpp', '#include "lol/net/new.hpp"\n'],
  ]);
  const db = new Map([['src/lol/a.cpp', [entry]]]);
  const files = ['src/lol/net/new.cpp', 'src/lol/net/new.hpp', 'tests/canary/new.cpp'];
  const found = units(files, db, sources);
  expect(found.skipped).toEqual(['tests/canary/new.cpp']);
  const [source, header] = found.units.map((u) =>
    syntaxCommand('g++-16', 16, u.entry, u.file.endsWith('.hpp') ? '/r/h.hpp' : undefined),
  );
  expect(source).toContain('/r/src/lol/net/new.cpp');
  expect(source).toContain('-I/r/src');
  expect(source).not.toContain('/r/src/lol/a.cpp');
  expect(header).toContain('/r/h.hpp');
  expect(header).not.toContain('/r/src/lol/net/new.cpp');
});

// The real compiler, on what only CI once refused.
const gcc = Bun.which('g++-13');
describe.skipIf(gcc === null)('GCC 13 stands in for 14', () => {
  let dir = '';
  beforeAll(() => {
    dir = mkdtempSync(join(tmpdir(), 'lol-gcc-'));
  });
  afterAll(() => rmSync(dir, { recursive: true, force: true }));

  const refused = async (name: string, text: string): Promise<string> => {
    const file = join(dir, name);
    writeFileSync(file, text);
    const source = join(dir, 'user.cpp');
    const command = `g++-16 -std=c++23 -Wall -Wextra -fno-range-for-ext-temps -c ${name.endsWith('.cpp') ? file : source}`;
    const unit = {
      file: name,
      entry: { directory: dir, file: name.endsWith('.cpp') ? file : source, command },
    };
    const [r] = await refusals(run, dir, { cxx: gcc ?? '', major: 13 }, [unit], 1);
    return r?.said ?? '';
  };

  // Seconds on a busy box.
  const slow = 120_000;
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
