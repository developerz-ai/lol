// bin/dev and bin/mem as a user starts them, in a checkout of their own whose cmake is a fake.

import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  cpSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const repo = join(import.meta.dir, '..');
let root = '';
let tools = '';
let elsewhere = '';

const program = (path: string, body: string): void =>
  writeFileSync(path, `#!/bin/sh\n${body}\n`, { mode: 0o755 });

beforeEach(() => {
  root = mkdtempSync(join(tmpdir(), 'lol-dev-'));
  for (const part of ['bin', 'scripts', 'package.json'])
    cpSync(join(repo, part), join(root, part), { recursive: true });
  writeFileSync(join(root, 'vcpkg.json'), '{"name":"lol"}\n');
  tools = join(root, 'tools');
  elsewhere = join(root, 'another-project');
  mkdirSync(elsewhere);
  mkdirSync(tools);
  mkdirSync(join(root, 'vcpkg'));
  program(join(root, 'vcpkg/vcpkg'), '');
  program(join(tools, 'c++-fake'), '');
  program(join(tools, 'ninja'), '');
  // Configures by leaving the files a build dir is known by; builds a `lol` and a `lol_tests` that
  // say how they were started. With a file `slow` there it only starts to.
  program(
    join(tools, 'cmake'),
    `echo "$*" >> '${root}/calls'
dir=build/debug$LOL_BUILD_SUFFIX
case "$*" in
--preset*) mkdir -p $dir; echo "CMAKE_CXX_COMPILER:STRING=${tools}/c++-fake" > $dir/CMakeCache.txt; : > $dir/build.ninja; exit ;;
esac
if [ -e '${root}/slow' ]; then echo $$ > '${root}/building'; exec sleep 60; fi
echo '[1/2] Building CXX object a.o'
for name in lol lol_tests; do
  printf '#!/bin/sh\\necho "%s:$*"; pwd; cat; grep SigIgn /proc/self/status; exit 7\\n' $name > $dir/$name
  chmod +x $dir/$name
done`,
  );
});
afterEach(() => rmSync(root, { recursive: true, force: true }));

const start = (script: string, args: readonly string[], more: Record<string, string> = {}) =>
  Bun.spawn([join(root, 'bin', script), ...args], {
    cwd: elsewhere,
    env: {
      ...process.env,
      PATH: `${tools}:${process.env['PATH']}`,
      VCPKG_ROOT: join(root, 'vcpkg'),
      CXX: join(tools, 'c++-fake'),
      CC: 'cc',
      LOL_SEAT: '',
      ULTIMATE_HEAVY_HOLD: 'a slot', // the box's queue is not this test's
      ...more,
    },
    stdin: new TextEncoder().encode('typed\n'),
    stdout: 'pipe',
    stderr: 'pipe',
  });

const ended = async (child: ReturnType<typeof start>) => ({
  code: await child.exited,
  out: await new Response(child.stdout).text(),
  err: await new Response(child.stderr).text(),
});

const calls = (): string[] => readFileSync(join(root, 'calls'), 'utf8').trim().split('\n');

describe('bin/dev', () => {
  test('builds lol alone, then is lol, where it was called: its arguments, stdin, stdout and exit', async () => {
    const got = await ended(start('dev', ['-p', 'a  b']));
    expect(got).toMatchObject({ code: 7, err: '' });
    expect(got.out).toStartWith(`lol:-p a  b\n${elsewhere}\ntyped\n`);
    // A shell gives a program no ignored signal; Bun ignores SIGPIPE, which `lol | head` needs.
    if (process.platform === 'linux') expect(got.out).toMatch(/SigIgn:\s0+$/m);
    expect(calls().at(-1)).toBe('--build --preset debug --target lol -- -k 0');
  });

  test('a red build is told by its errors, and lol is not started; -- hands lol its own -h', async () => {
    expect((await ended(start('dev', ['--', '-h']))).out).toStartWith('lol:-h\n');
    program(join(tools, 'cmake'), 'echo "src/lol/a.cpp:1:1: error: boom"; exit 1');
    const red = await ended(start('dev', ['-v']));
    expect(red).toMatchObject({ code: 1, out: '' });
    expect(red.err).toContain('src/lol/a.cpp:1:1: error: boom');
    expect(red.err).toContain('bin/dev: debug build is red');
  });

  test('killed while it builds, it takes the build along', async () => {
    writeFileSync(join(root, 'slow'), '');
    const child = start('dev', ['-v']);
    const pid = join(root, 'building');
    while (!existsSync(pid) || readFileSync(pid, 'utf8') === '') await Bun.sleep(5);
    child.kill('SIGTERM');
    await child.exited;
    const building = Number(readFileSync(pid, 'utf8'));
    let alive = true;
    for (let i = 0; alive && i < 100; i += 1) {
      await Bun.sleep(20);
      try {
        process.kill(building, 0);
      } catch {
        alive = false;
      }
    }
    if (alive) process.kill(building);
    expect(alive).toBe(false);
  });

  test('a seat builds and runs in its own directory; a bad name is 64', async () => {
    expect((await ended(start('dev', [], { LOL_SEAT: 'ui' }))).code).toBe(7);
    expect(readdirSync(join(root, 'build'))).toEqual(['debug@ui']);
    expect((await ended(start('dev', [], { LOL_SEAT: 'a/b' }))).code).toBe(64);
  });
});

describe('bin/mem', () => {
  test('valgrind runs the tests, or lol with --lol, building only that', async () => {
    program(join(tools, 'valgrind'), 'for a; do :; done; echo "valgrind:$*"; exit 99');
    const tests = await ended(start('mem', ['valgrind', '[net]']));
    expect(tests.code).toBe(99);
    expect(tests.out).toMatch(
      /^valgrind:.*--error-exitcode=99 .*build\/debug\/lol_tests \[net\]$/m,
    );
    expect(calls().at(-1)).toContain('--target lol_tests');
    const lol = await ended(start('mem', ['valgrind', '--lol', '-v']));
    expect(lol.out).toMatch(/build\/debug\/lol -v$/m);
    expect(calls().at(-1)).toContain('--target lol --');
  });

  test("heaptrack's summary is printed and its data file named; its program's failure is told", async () => {
    // As heaptrack does: `-o <base>` becomes <base>.zst.
    program(join(tools, 'heaptrack'), 'echo "tracking $3 $4"; echo data > "$2.zst"; exit 3');
    program(
      join(tools, 'heaptrack_print'),
      'echo noise; echo "total runtime: 1s."; echo "peak heap memory: 2M"; echo "temporary memory allocations: 4"; echo "more noise"',
    );
    const got = await ended(start('mem', ['heaptrack', '[net]']));
    expect(got.code).toBe(3);
    expect(got.out).toContain('total runtime: 1s.\npeak heap memory: 2M\ntemporary memory');
    expect(got.out).not.toContain('noise');
    expect(got.err).toMatch(/profile in \S*tmp\/lol\/heaptrack\.lol_tests\.\d+\.zst/);
  });

  test('anything else is bad usage; a missing tool refuses before the build', async () => {
    expect((await ended(start('mem', ['massif']))).code).toBe(64);
    expect((await ended(start('mem', []))).code).toBe(64);
    for (const tool of ['bash', 'dirname', 'bun'])
      symlinkSync(Bun.which(tool) ?? tool, join(tools, tool));
    const bare = await ended(start('mem', ['valgrind'], { PATH: tools }));
    expect(bare.err).toContain('missing valgrind');
    expect(bare.code).toBe(75);
  });
});
