// bin/dev and bin/mem as a user starts them, in a checkout of their own whose cmake is a fake.

import { afterEach, beforeEach, describe, expect, setDefaultTimeout, test } from 'bun:test';
import { existsSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { Checkout } from './lib/checkout-fixture';

// Each case starts bin/ scripts: bun's 5 s are too few on a busy box. As in bin/check.
setDefaultTimeout(30_000);

let at: Checkout;
beforeEach(() => {
  at = new Checkout();
});
afterEach(() => at[Symbol.dispose]());

describe('bin/dev', () => {
  test('builds lol alone, then is lol, where it was called: its arguments, stdin, stdout and exit', async () => {
    const got = await at.run('dev', ['-p', 'a  b']);
    expect(got).toMatchObject({ code: 7, err: '' });
    expect(got.out).toStartWith(`lol:-p a  b\n${at.elsewhere}\ntyped\n`);
    // A shell gives a program no ignored signal; Bun ignores SIGPIPE, which `lol | head` needs.
    if (process.platform === 'linux') expect(got.out).toMatch(/SigIgn:\s0+$/m);
    expect(at.calls().at(-1)).toBe('cmake --build --preset debug --target lol -- -k 0');
  });

  test('a red build is told by its errors, and lol is not started; -- hands lol its own -h', async () => {
    expect((await at.run('dev', ['--', '-h'])).out).toStartWith('lol:-h\n');
    at.tool('cmake', 'echo "src/lol/a.cpp:1:1: error: boom"; exit 1');
    const red = await at.run('dev', ['-v']);
    expect(red).toMatchObject({ code: 1, out: '' });
    expect(red.err).toContain('src/lol/a.cpp:1:1: error: boom');
    expect(red.err).toContain('bin/dev: debug build is red');
  });

  test("in a CI job the build is told whole, on stderr: lol's own output stays its own", async () => {
    const got = await at.run('dev', ['-v'], { GITHUB_ACTIONS: 'true' });
    expect(got.err).toContain('::group::bin/dev: debug build\n[1/2] Building CXX object a.o\n');
    expect(got.out).toStartWith('lol:-v\n');
  });

  test('its note says that it may queue for as long as a configure may', async () => {
    expect((await at.run('dev', ['-v'])).code).toBe(7); // a binary is there from now on
    const note = join(at.root, 'note');
    at.tool(
      'cmake',
      `case "$*" in *--build*) ;; *) cat build/debug/.lol-lock > '${note}' ;; esac; exit 1`,
    );
    rmSync(join(at.root, 'build/debug/build.ninja'));
    at.tool('heavy', 'exec "$@"');
    await at.run('dev', ['-v'], { ULTIMATE_HEAVY_HOLD: undefined });
    expect(JSON.parse(readFileSync(note, 'utf8'))).toMatchObject({ queues: true });
  });

  test('killed while it builds, it takes the build along', async () => {
    writeFileSync(join(at.root, 'slow'), '');
    const child = at.start('dev', ['-v']);
    const pid = join(at.root, 'building');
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
    expect((await at.run('dev', [], { LOL_SEAT: 'ui' })).code).toBe(7);
    expect(readdirSync(join(at.root, 'build'))).toEqual(['debug@ui']);
    expect((await at.run('dev', [], { LOL_SEAT: 'a/b' })).code).toBe(64);
  });
});

describe('bin/mem', () => {
  test('valgrind runs the tests, or lol with --lol, building only that', async () => {
    at.tool('valgrind', 'for a; do :; done; echo "valgrind:$*"; exit 99');
    const tests = await at.run('mem', ['valgrind', '[net]']);
    expect(tests.code).toBe(99);
    expect(tests.out).toMatch(
      /^valgrind:.*--error-exitcode=99 .*build\/debug\/lol_tests \[net\]$/m,
    );
    expect(at.calls().at(-1)).toContain('--target lol_tests');
    const lol = await at.run('mem', ['valgrind', '--lol', '-v']);
    expect(lol.out).toMatch(/build\/debug\/lol -v$/m);
    expect(at.calls().at(-1)).toContain('--target lol --');
  });

  test("heaptrack's summary is printed and its data file named; its program's failure is told", async () => {
    // As heaptrack does: `-o <base>` becomes <base>.zst.
    at.tool('heaptrack', 'echo "tracking $3 $4"; echo data > "$2.zst"; exit 3');
    at.tool(
      'heaptrack_print',
      'echo noise; echo "total runtime: 1s."; echo "peak heap memory: 2M"; echo "temporary memory allocations: 4"; echo "more noise"',
    );
    const got = await at.run('mem', ['heaptrack', '[net]']);
    expect(got.code).toBe(3);
    expect(got.out).toContain('total runtime: 1s.\npeak heap memory: 2M\ntemporary memory');
    expect(got.out).not.toContain('noise');
    expect(got.err).toMatch(/profile in \S*tmp\/lol\/heaptrack\.lol_tests\.\d+\.zst/);
  });

  test('a profile nobody can read is red', async () => {
    at.tool('heaptrack', 'echo data > "$2.zst"');
    at.tool('heaptrack_print', 'echo "bad magic" >&2; exit 2');
    const got = await at.run('mem', ['heaptrack', '[net]']);
    expect(got.code).toBe(1);
    expect(got.err).toContain('heaptrack_print cannot read it: bad magic');
  });

  test('anything else is bad usage; a missing tool refuses before the build', async () => {
    expect((await at.run('mem', ['massif'])).code).toBe(64);
    expect((await at.run('mem', [])).code).toBe(64);
    // Bun by its own path: the one on PATH may be a version manager's shim, which needs more.
    for (const tool of ['bash', 'dirname', 'bun'])
      symlinkSync(
        tool === 'bun' ? process.execPath : (Bun.which(tool) ?? tool),
        join(at.tools, tool),
      );
    const bare = await at.run('mem', ['valgrind'], { PATH: at.tools });
    expect(bare.err).toContain('missing valgrind');
    expect(bare.code).toBe(75);
  });
});
