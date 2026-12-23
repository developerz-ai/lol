import { afterAll, beforeEach, describe, expect, setSystemTime, test } from 'bun:test';
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  realpathSync,
  renameSync,
  rmSync,
  statSync,
  symlinkSync,
  unlinkSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import type { Runner, RunOptions } from './exec';
import { fakeRunner } from './fake-runner';
import {
  cacheDir,
  depfilePaths,
  distinctCommands,
  drifted,
  ENV_IN_KEY,
  Files,
  type Fingerprint,
  fingerprint,
  forClang,
  type KeyInputs,
  preprocessFlags,
  rerooted,
  splitHeaders,
  TICK_MS,
  TidyCache,
  tidyEnv,
  toolFiles,
  Uncacheable,
  unrooted,
  words,
} from './tidy-cache';

const top = realpathSync(mkdtempSync(join(tmpdir(), 'lol-tidy-cache-')));
afterAll(() => rmSync(top, { recursive: true, force: true }));

const put = (path: string, text: string): void => {
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, text);
};

const SOURCE = '#include "a.hpp"\nint f(int* p) { return *p; } // NOLINT\n';

interface Extra {
  /** Added to the preprocessor's text, to its -v output, to the files it says it read. */
  readonly text?: string;
  readonly driver?: string;
  readonly headers?: readonly string[];
}

/** A checkout with one translation unit, its build dir, a vendor header and a clang-tidy. */
interface World {
  readonly dir: string;
  readonly inputs: KeyInputs;
  readonly run: Runner;
  /** What the preprocessor was last given. */
  readonly asked: { argv: readonly string[]; env: RunOptions['env'] };
  readonly also: (extra: Extra) => void;
}

const vendor = join(top, 'vendor');
const llvm = join(top, 'llvm');

function world(name: string, preset = 'debug'): World {
  const root = join(top, name);
  const build = join(root, 'build', preset);
  const scratch = join(top, `${name}-scratch`);
  mkdirSync(scratch, { recursive: true });
  mkdirSync(build, { recursive: true });
  put(join(root, '.clang-tidy'), 'Checks: bugprone-*\n');
  put(join(root, 'src/lol/net/a.cpp'), SOURCE);
  put(join(root, 'src/lol/net/a.hpp'), 'int g(); // ours\n');
  put(join(vendor, 'include/v.hpp'), 'int v(); // theirs\n');
  put(join(llvm, 'clang-tidy'), 'program');
  put(join(llvm, 'libclang-cpp.so'), 'library');
  const source = join(root, 'src/lol/net/a.cpp');
  let extra: Extra = {};
  const asked: World['asked'] = { argv: [], env: {} };
  // Clang's preprocessor, as far as the key can tell: comments go, line markers and the
  // dependency file name what was read.
  const { run } = fakeRunner((argv, options) => {
    Object.assign(asked, { argv, env: options.env });
    const read = [source, join(root, 'src/lol/net/a.hpp'), join(vendor, 'include/v.hpp')];
    const deps = argv[argv.indexOf('-MF') + 1] ?? '';
    // A space in a path as Clang writes it here, and as CMake does in a command (below).
    const named = [...read, ...(extra.headers ?? [])].map((f) => f.replaceAll(' ', '\\ '));
    writeFileSync(deps, `a.o: \\\n  ${named.join(' \\\n  ')}\n`);
    const text = read.map((f) => `# 1 "${f}"\n${readFileSync(f, 'utf8').replace(/ *\/\/.*/g, '')}`);
    writeFileSync(argv[argv.lastIndexOf('-o') + 1] ?? '', text.join('') + (extra.text ?? ''));
    return {
      stderr: `-cc1 -fdebug-compilation-dir=${build} -dependency-file ${deps}\n${extra.driver ?? ''}`,
    };
  });
  return {
    dir: root,
    run,
    asked,
    also: (e) => {
      extra = e;
    },
    inputs: {
      tool: [join(llvm, 'clang-tidy'), join(llvm, 'libclang-cpp.so')],
      judge: 'judge-1',
      argv: ['-p', scratch, '--quiet', 'src/lol/net/a.cpp'],
      entries: [
        {
          directory: build,
          file: source,
          command: `"${top}/bin/g++" "-I${root}/src" -Wall -o a.o -c "${source}"`,
          output: 'a.o',
        },
      ],
      preprocessor: join(llvm, 'clang++'),
      places: { root, build, scratch },
      env: { PATH: '/bin', EDITOR: 'vi' },
    },
  };
}

const print = async (w: World, over: Partial<KeyInputs> = {}): Promise<Fingerprint> => {
  const got = await fingerprint({ ...w.inputs, ...over }, w.run, new Files());
  if (got instanceof Uncacheable) throw new Error(got.why);
  return got;
};
const key = async (w: World, over: Partial<KeyInputs> = {}): Promise<string> =>
  (await print(w, over)).key;

let w: World;
beforeEach(() => {
  for (const name of readdirSync(top)) rmSync(join(top, name), { recursive: true, force: true });
  w = world('one');
});

/** The key before and after `change`, over the same world. */
async function changed(change: () => void): Promise<boolean> {
  const before = await key(w);
  expect(await key(w)).toBe(before); // same inputs, same key: the change alone decides
  change();
  return (await key(w)) !== before;
}

describe('the key changes with every input of the verdict', () => {
  test('a NOLINT comment removed from the source: the preprocessed text is the same', async () => {
    const text = async (): Promise<string> => {
      await w.run(['clang++', '-MF', join(top, 'd'), '-o', join(top, 'i')]);
      return readFileSync(join(top, 'i'), 'utf8');
    };
    const before = await text();
    expect(
      await changed(() => put(join(w.dir, 'src/lol/net/a.cpp'), SOURCE.replace(' // NOLINT', ''))),
    ).toBe(true);
    expect(await text()).toBe(before);
  });

  test('a comment in a header of ours', async () => {
    expect(await changed(() => put(join(w.dir, 'src/lol/net/a.hpp'), 'int g();\n'))).toBe(true);
  });

  test('a comment in a third-party header', async () => {
    expect(await changed(() => put(join(vendor, 'include/v.hpp'), 'int v();\n'))).toBe(true);
  });

  test('the preprocessed text, every file being the same (__has_include, a predefined macro)', async () => {
    expect(await changed(() => w.also({ text: 'int only_when_found;\n' }))).toBe(true);
  });

  test('a last line without a newline', async () => {
    w.also({ text: 'int x;' });
    expect(await changed(() => w.also({ text: 'int y;' }))).toBe(true);
  });

  test("what the driver made of the command and the machine (its GCC, Clang's config file)", async () => {
    const driver = 'Selected GCC installation: 17\n';
    expect(await changed(() => w.also({ driver }))).toBe(true);
  });

  test('one more file read, even an empty one', async () => {
    const empty = join(vendor, 'include/empty.hpp');
    put(empty, '');
    expect(await changed(() => w.also({ headers: [empty] }))).toBe(true);
  });

  test('the path of a file: the same bytes elsewhere', async () => {
    const [one, two] = [join(vendor, 'include/x.hpp'), join(vendor, 'other/x.hpp')];
    for (const path of [one, two]) put(path, '');
    w.also({ headers: [one] });
    expect(await changed(() => w.also({ headers: [two] }))).toBe(true);
  });

  test('the .clang-tidy at the root', async () => {
    expect(await changed(() => put(join(w.dir, '.clang-tidy'), 'Checks: "*"\n'))).toBe(true);
  });

  test("a new .clang-tidy in the source's directory", async () => {
    expect(await changed(() => put(join(w.dir, 'src/lol/net/.clang-tidy'), 'Checks: "-*"\n'))).toBe(
      true,
    );
  });

  test('a new .clang-tidy beside a header (identifier-naming reads that one)', async () => {
    expect(await changed(() => put(join(vendor, 'include/.clang-tidy'), 'Checks: "-*"\n'))).toBe(
      true,
    );
  });

  test('a .clang-tidy above the checkout (InheritParentConfig reaches it)', async () => {
    expect(await changed(() => put(join(top, '.clang-tidy'), 'Checks: "-*"\n'))).toBe(true);
  });

  test('a .clang-tidy-ignore', async () => {
    expect(await changed(() => put(join(w.dir, '.clang-tidy-ignore'), 'src/*\n'))).toBe(true);
  });

  test('a flag of the compile command', async () => {
    const entries = w.inputs.entries.map((e) => ({
      ...e,
      command: e.command?.replace('-Wall', '-Wall -Wextra') ?? '',
    }));
    expect(await key(w, { entries })).not.toBe(await key(w));
  });

  test('a second compile command for the same file', async () => {
    const entries = [...w.inputs.entries, ...w.inputs.entries];
    expect(await key(w, { entries })).not.toBe(await key(w));
  });

  test('a file a flag names: a response file', async () => {
    const flags = join(w.dir, 'build/debug/flags.rsp');
    put(flags, '-Wall');
    const entries = w.inputs.entries.map((e) => ({
      directory: e.directory,
      file: e.file,
      arguments: ['clang++', '@flags.rsp', '-c', e.file],
    }));
    const before = await key(w, { entries });
    put(flags, '-Wextra');
    expect(await key(w, { entries })).not.toBe(before);
  });

  test("a Clang config file beside the command's compiler", async () => {
    mkdirSync(join(top, 'bin'));
    expect(await changed(() => put(join(top, 'bin/clang++.cfg'), '-Wall'))).toBe(true);
  });

  test("clang-tidy's own flags", async () => {
    const argv = [...w.inputs.argv, '--extra-arg=-DX'];
    expect(await key(w, { argv })).not.toBe(await key(w));
  });

  test('the clang-tidy program, and the LLVM library that holds the checks', async () => {
    expect(await changed(() => put(join(llvm, 'clang-tidy'), 'rebuilt'))).toBe(true);
    expect(await changed(() => put(join(llvm, 'libclang-cpp.so'), 'rebuilt'))).toBe(true);
  });

  test('the scripts that judge its output', async () => {
    expect(await key(w, { judge: 'judge-2' })).not.toBe(await key(w));
  });

  test.each([...ENV_IN_KEY])('%s in the environment', async (name) => {
    const env = { ...w.inputs.env, [name]: '/elsewhere' };
    expect(await key(w, { env })).not.toBe(await key(w));
  });
});

describe('what is not in the key cannot reach clang-tidy, or cannot matter', () => {
  test('any other variable is taken out of its environment', async () => {
    const env = { ...w.inputs.env, CCC_OVERRIDE_OPTIONS: '+-w', SOURCE_DATE_EPOCH: '1' };
    expect(await key(w, { env })).toBe(await key(w));
    await key(w, { env });
    expect(w.asked.env).toEqual({
      PATH: '/bin',
      EDITOR: undefined,
      CCC_OVERRIDE_OPTIONS: undefined,
      SOURCE_DATE_EPOCH: undefined,
    });
    expect(tidyEnv({ CPATH: '/x', LANG: 'C' })).toEqual({ CPATH: '/x', LANG: undefined });
  });

  test('two checkouts, two build dirs, the same inputs: one key', async () => {
    expect(await key(world('two', 'debug@seat'))).toBe(await key(w));
  });

  test('a worktree under a checkout with the same .clang-tidy: one key', async () => {
    expect(await key(world('one/.claude/worktrees/x'))).toBe(await key(w));
  });

  test('a worktree with its own .clang-tidy: the other one above it may be inherited', async () => {
    const tree = world('one/.claude/worktrees/x');
    const alone = world('two');
    for (const c of [tree, alone]) put(join(c.dir, '.clang-tidy'), 'Checks: "*"\n');
    expect(await key(tree)).not.toBe(await key(alone));
  });

  test('a checkout under a directory the path patterns match is judged by its own path', async () => {
    const matched = world('src/lol');
    expect(await key(matched)).not.toBe(await key(w));
    expect(await key(world('tests/lol'))).not.toBe(await key(matched));
  });

  const everywhere = (worlds: readonly World[], rules: string): void => {
    for (const { dir } of worlds) put(join(dir, '.clang-tidy'), rules);
  };

  test("lol's own .clang-tidy: two checkouts share results", async () => {
    const two = world('two');
    everywhere([w, two], readFileSync(join(import.meta.dir, '../../.clang-tidy'), 'utf8'));
    expect(await key(two)).toBe(await key(w));
  });

  test.each([
    `HeaderFilterRegex: '^${top}/one/'`,
    "HeaderFilterRegex: 'one'",
    "ExcludeHeaderFilterRegex: '.*/two/.*'",
    `CheckOptions:\n  - { key: x.IgnoreHeaders, value: 'one' }`,
  ])('a filter that may match on the checkout itself (%s): each has its own', async (rule) => {
    const two = world('two');
    everywhere([w, two], `Checks: bugprone-*\n${rule}\n`);
    expect(await key(two)).not.toBe(await key(w));
    expect(await key(w)).toBe(await key(w));
  });

  test('a unit that can read its own path (__FILE__, a define): each checkout has its own', async () => {
    const names = (at: World, path: string) =>
      at.also({ text: `static_assert(sizeof("${path}/a.cpp") < 40);\n` });
    const [two, seat] = [world('two'), world('one', 'debug@seat')];
    names(two, two.dir);
    names(w, w.dir);
    names(seat, seat.dir);
    expect(await key(two)).not.toBe(await key(w));
    expect(await key(seat)).toBe(await key(w)); // the same path: one checkout, two build dirs
    names(w, w.inputs.places.build);
    names(seat, seat.inputs.places.build);
    expect(await key(seat)).not.toBe(await key(w));
  });

  test('a source_location outside the standard library: a caller may read its own path', async () => {
    const two = world('two');
    const seat = world('one', 'debug@seat');
    const every = [w, two, seat];
    const where =
      'constexpr int where(std::source_location l = std::source_location::current());\n';
    // Third-party or ours, the header alone tells nothing of its callers.
    for (const header of ['vendor/include/v.hpp', 'one/src/a.hpp']) {
      for (const at of every) at.also({ text: `# 9 "${top}/${header}" 2\n${where}` });
      expect(await key(two)).not.toBe(await key(w));
      expect(await key(seat)).toBe(await key(w)); // no code of the build dir's: its path is not read
    }
    // The standard library's own header is in most units and calls nothing.
    const std = '# 9 "/usr/include/c++/16/source_location" 2 3\nstruct source_location {};\n';
    for (const at of every) at.also({ text: std });
    expect(await key(two)).toBe(await key(w));
  });

  test('a source_location in a unit with a generated header: the build dir is read too', async () => {
    const seat = world('one', 'debug@seat');
    for (const at of [w, seat]) {
      const generated = `# 1 "${at.inputs.places.build}/generated/lol/x.hpp" 1\nint x = where();\n`;
      at.also({ text: `# 9 "${vendor}/v.hpp" 2\nauto l = __builtin_FILE();\n${generated}` });
    }
    expect(await key(seat)).not.toBe(await key(w));
  });

  test('a text longer than one read, paths across the seams: still one key', async () => {
    const two = world('two/with/a/longer/path');
    for (const at of [w, two]) at.also({ text: `# 1 "${at.dir}/a.hpp" 2\n`.repeat(100_000) });
    expect(await key(two)).toBe(await key(w));
  });
});

describe('fingerprint', () => {
  test('a failed preprocessor is a reason, not a key', async () => {
    const { run } = fakeRunner(() => ({ code: 1, stderr: 'no such header' }));
    const got = await fingerprint(w.inputs, run, new Files());
    expect(got).toBeInstanceOf(Uncacheable);
  });

  test('a line too long to hold is a reason, not a key', async () => {
    w.also({ text: `${'x,'.repeat(3 << 20)}\n` });
    const got = await fingerprint(w.inputs, w.run, new Files());
    expect(got instanceof Uncacheable && got.why).toContain('a line over 4 MiB');
  });

  test("it never writes the compile's own outputs", async () => {
    const flags = ['-MD', '-MMD', '-MT', 'a.o', '-MF', 'a.o.d', '-MQ', 'q', '-o', 'a.o', '-c'];
    expect(preprocessFlags(['g++', '-Wall', ...flags, 'a.cpp'])).toEqual(['-Wall', 'a.cpp']);
    await key(w);
    expect(w.asked.argv).toContain('-D__clang_analyzer__');
    expect(w.asked.argv).not.toContain('a.o');
  });
});

describe('drifted: the result is kept only when clang-tidy read what the key is made of', () => {
  const settle = () => Bun.sleep(TICK_MS + 20);
  const headers = () => [join(w.dir, 'src/lol/net/a.hpp'), join(vendor, 'include/v.hpp')];

  test('nothing moved: keep it', async () => {
    await settle();
    expect(drifted(await print(w), headers(), w.dir, new Files())).toBeUndefined();
  });

  test('a source written a moment ago could change again unseen', async () => {
    const at = join(w.dir, 'src/lol/net/a.cpp');
    await settle();
    put(at, SOURCE);
    expect(drifted(await print(w), headers(), w.dir, new Files())).toContain('changed meanwhile');
  });

  test('a file edited while clang-tidy ran, even back to the same bytes', async () => {
    await settle();
    const before = await print(w);
    const files = new Files();
    put(join(w.dir, 'src/lol/net/a.hpp'), 'int g(); // ours\n');
    await settle();
    expect(drifted(before, headers(), w.dir, files)).toContain('changed meanwhile');
  });

  test('a .clang-tidy edited while clang-tidy read it, then restored', async () => {
    const rules = join(w.dir, '.clang-tidy');
    const text = readFileSync(rules, 'utf8');
    await settle();
    const before = await print(w);
    put(rules, 'Checks: "-*"\n');
    put(rules, text);
    await settle();
    expect(drifted(before, headers(), w.dir, new Files())).toContain('changed meanwhile');
  });

  test('a .clang-tidy written a moment ago could change again unseen', async () => {
    await settle();
    const rules = join(w.dir, '.clang-tidy');
    put(rules, 'Checks: bugprone-*\n');
    setSystemTime(statSync(rules).ctime); // a moment ago, however busy the box is
    const before = await print(w).finally(() => setSystemTime());
    await settle();
    expect(drifted(before, headers(), w.dir, new Files())).toContain('changed meanwhile');
  });

  test('a file deleted, a .clang-tidy that appeared, a clang-tidy that was upgraded', async () => {
    for (const change of [
      () => unlinkSync(join(vendor, 'include/v.hpp')),
      () => put(join(w.dir, 'src/.clang-tidy'), 'Checks: "*"\n'),
      () => renameSync(join(llvm, 'libclang-cpp.so'), join(llvm, 'clang-tidy')),
    ]) {
      w = world('one');
      rmSync(join(w.dir, 'src/.clang-tidy'), { force: true });
      await settle();
      const before = await print(w);
      change();
      expect(drifted(before, headers(), w.dir, new Files())).toContain('changed meanwhile');
    }
  });

  test('a header clang-tidy read and the preprocessor did not', async () => {
    await settle();
    const before = await print(w);
    put(join(vendor, 'other.hpp'), '');
    const seen = [...headers(), join(vendor, 'other.hpp')];
    expect(drifted(before, seen, w.dir, new Files())).toContain('does not cover');
    expect(drifted(before, [], w.dir, new Files())).toContain('listed no header');
  });

  test('the same header by another name (.., a symlink) is covered', async () => {
    await settle();
    const before = await print(w);
    symlinkSync(vendor, join(top, 'link'));
    const seen = ['../../src/lol/net/a.hpp', join(top, 'link/include/v.hpp')];
    expect(drifted(before, seen, w.inputs.places.build, new Files())).toBeUndefined();
  });
});

describe('reading Clang', () => {
  test('words: the quoting CMake writes', () => {
    expect(words(`g++ -DA=\\"\\" -DB="x y" '-DC=a"b' "-Dd=\\"q\\"" ''  a\\ b.cpp`)).toEqual([
      'g++',
      '-DA=""',
      '-DB=x y',
      '-DC=a"b',
      '-Dd="q"',
      '',
      'a b.cpp',
    ]);
  });

  test('distinctCommands: one entry per set of flags, whatever object each writes', () => {
    const entry = (target: string, flags = '') => ({
      directory: '/b',
      file: '/a.cpp',
      command: `g++ ${flags} -o ${target}/a.o -c /a.cpp`,
      output: `${target}/a.o`,
    });
    const [one, two, other] = [entry('one'), entry('two'), entry('three', '-DX')];
    expect(distinctCommands([one, two, other])).toEqual([one, other]);
  });

  test.each(['-fno-range-for-ext-temps', '-Werror'])(
    'forClang: %s is left out as a word, never out of a value',
    (flag) => {
      const at = { directory: '/b', file: '/a.cpp' };
      const command = `g++ -DHELP="Pass ${flag}" ${flag} -c /a.cpp`;
      const without = { ...at, arguments: ['g++', `-DHELP=Pass ${flag}`, '-c', '/a.cpp'] };
      expect(forClang({ ...at, command })).toEqual(without);
      expect(forClang({ ...without, arguments: [...without.arguments, flag] })).toEqual(without);
      expect(forClang({ ...at, command: 'g++ -c /a.cpp' })).toEqual({
        ...at,
        command: 'g++ -c /a.cpp',
      });
    },
  );

  test('depfilePaths: continuation lines, escaped spaces, dollars and hashes', () => {
    expect(depfilePaths('a.o: /x/a.cpp \\\n  /x/b\\ c.hpp /x/$$d.hpp \\\n /x/e\\#f.hpp\n')).toEqual(
      ['/x/a.cpp', '/x/b c.hpp', '/x/$d.hpp', '/x/e#f.hpp'],
    );
  });

  test('splitHeaders: the -H lines go, everything else stays', () => {
    const stderr = '. /x/a.hpp\n.. /x/b.hpp\n1 warning generated.\n';
    expect(splitHeaders(stderr)).toEqual({
      headers: ['/x/a.hpp', '/x/b.hpp'],
      rest: '1 warning generated.\n',
    });
  });

  test('unrooted: whole path components only, and back', () => {
    const places = { root: '/w/lol', build: '/w/lol/build/debug', scratch: '/tmp/s' };
    const text =
      '"/w/lol/src/a.cpp" -I/w/lol/build/debug/generated /w/lol2/x /w/lol/build/debug@ui';
    const out = unrooted(text, places);
    expect(out).toBe('"\0root/src/a.cpp" -I\0build/generated /w/lol2/x \0root/build/debug@ui');
    expect(rerooted(out, places)).toBe(text);
  });

  test('toolFiles: the program and its LLVM libraries; a wrapper script is not clang-tidy', async () => {
    const tool = join(top, 'elf');
    put(tool, '\x7fELF');
    const lib = join(top, 'a b/libLLVM.so.19.1');
    put(lib, '');
    const ldd = `\tlibLLVM.so.19.1 => ${lib} (0x7f)\n\tlibc.so.6 => /lib/libc.so.6 (0x7f)\n`;
    const { run } = fakeRunner(() => ({ stdout: ldd }));
    expect(await toolFiles(run, tool, {})).toEqual([tool, lib]);
    const broken = fakeRunner(() => ({ code: 1, stderr: 'ldd: exited with unknown exit code' }));
    expect(await toolFiles(broken.run, tool, {})).toEqual([]);
    const fixed = fakeRunner(() => ({ code: 1, stderr: 'not a dynamic executable' }));
    expect(await toolFiles(fixed.run, tool, {})).toEqual([tool]);
    put(tool, '#!/bin/sh\nexec other-tidy "$@"\n');
    expect(await toolFiles(run, tool, {})).toEqual([]);
  });
});

describe('the store', () => {
  const k = 'ab'.padEnd(64, '0');
  const clean = { log: 'x.cpp:1:1: warning: y\n', dropped: 2 };
  const cache = () => new TidyCache(join(top, 'cache'));
  const entry = () => join(top, 'cache', k.slice(0, 2), k.slice(2));

  test('what was put comes back; nothing else does', () => {
    expect(cache().get(k)).toBeUndefined();
    cache().put(k, clean);
    expect(cache().get(k)).toEqual(clean);
    expect(cache().get('cd'.padEnd(64, '0'))).toBeUndefined();
  });

  test('a torn entry, or one under the wrong name, is a miss and is written again', () => {
    cache().put(k, clean);
    const whole = readFileSync(entry(), 'utf8');
    for (const text of ['', whole.slice(0, -3), '\0'.repeat(whole.length), 'null', '{}']) {
      writeFileSync(entry(), text);
      expect(cache().get(k)).toBeUndefined();
    }
    writeFileSync(entry(), whole.replace(k, 'ef'.padEnd(64, '0')));
    expect(cache().get(k)).toBeUndefined();
    cache().put(k, clean);
    expect(cache().get(k)).toEqual(clean);
  });

  test('a directory that cannot be written throws and leaves nothing behind', () => {
    put(join(top, 'cache'), 'a file');
    expect(() => cache().put(k, clean)).toThrow();
  });

  test('prune: by last use, which a hit renews', () => {
    const day = 86_400_000;
    const old = 'cd'.padEnd(64, '0');
    for (const name of [k, old]) cache().put(name, clean);
    const then = new Date(Date.now() - 20 * day);
    for (const f of [entry(), join(top, 'cache/cd', old.slice(2))]) utimesSync(f, then, then);
    cache().get(k);
    expect(cache().prune(14 * day, false)).toEqual({ kept: 1, stale: 1 });
    expect(cache().prune(14 * day, true)).toEqual({ kept: 1, stale: 1 });
    expect(cache().prune(14 * day, true)).toEqual({ kept: 1, stale: 0 });
    expect(cache().get(k)).toEqual(clean);
    expect(cache().get(old)).toBeUndefined();
  });

  test('processes writing one entry at once: a reader sees it whole or not at all', async () => {
    const script = `import { TidyCache } from ${JSON.stringify(join(import.meta.dir, 'tidy-cache.ts'))};
      const cache = new TidyCache(process.argv[1]);
      for (let i = 0; i < 300; i += 1) cache.put('${k}', { log: 'z'.repeat(200_000), dropped: 1 });`;
    const writers = [1, 2, 3].map(() =>
      Bun.spawn(['bun', '-e', script, join(top, 'cache')], { stdout: 'ignore', stderr: 'pipe' }),
    );
    let running = true;
    const ended = Promise.all(writers.map((p) => p.exited)).finally(() => {
      running = false;
    });
    let reads = 0;
    while (running) {
      if (existsSync(entry())) {
        expect(cache().get(k)?.log.length).toBe(200_000);
        reads += 1;
      }
      await Bun.sleep(1);
    }
    expect(await ended).toEqual([0, 0, 0]);
    expect(reads).toBeGreaterThan(0);
    expect(readdirSync(dirname(entry()))).toEqual([k.slice(2)]); // no partial file left
  });

  test('the directory: XDG_CACHE_HOME, else ~/.cache', () => {
    expect(cacheDir({ HOME: '/h' })).toBe('/h/.cache/lol-tidy');
    expect(cacheDir({ HOME: '/h', XDG_CACHE_HOME: '' })).toBe('/h/.cache/lol-tidy');
    expect(cacheDir({ HOME: '/h', XDG_CACHE_HOME: '/c' })).toBe('/c/lol-tidy');
  });
});
