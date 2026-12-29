import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join, relative } from 'node:path';
import { run } from './exec';
import { ScriptExit } from './exit';
import { fakeRunner, line } from './fake-runner';
import {
  cpuShare,
  ctestResult,
  Digest,
  digestFile,
  machineCpu,
  parseCcacheStats,
  runName,
  Steps,
  timeLimited,
} from './log';

const digest = (text: string): string[] => {
  const d = new Digest();
  for (const l of text.split('\n')) d.push(l);
  return d.lines();
};

describe('Digest', () => {
  test('a keep-going build lists every failed file, then each diagnostic once', () => {
    const got = digest(
      [
        '[1/9] Building CXX object a.o',
        'FAILED: CMakeFiles/lol_core.dir/src/lol/a.cpp.o',
        'src/lol/a.cpp:1:1: error: one',
        'FAILED: CMakeFiles/lol_tests.dir/tests/b_test.cpp.o',
        'tests/b_test.cpp:2:2: error: two',
        'src/lol/a.cpp:1:1: error: one',
        'ninja: build stopped',
      ].join('\n'),
    );
    expect(got).toEqual([
      'failed to build (2):',
      '  CMakeFiles/lol_core.dir/src/lol/a.cpp.o',
      '  CMakeFiles/lol_tests.dir/tests/b_test.cpp.o',
      'diagnostics:',
      'src/lol/a.cpp:1:1: error: one',
      'tests/b_test.cpp:2:2: error: two',
    ]);
  });

  test("ctest's noise is not a failure; its failed entries and closing list are", () => {
    const got = digest(
      [
        '      Start 40: maintenance: a missing gh only means no PR info',
        ' 41/117 Test #40: maintenance: a missing gh ... Passed 3.51 sec',
        '113/117 Test #121: lib_test ....***Failed   15.50 sec',
        'The following tests FAILED:',
        '\t121 - lib_test (Failed)',
        '\t122 - e2e/a paste (of megabytes) (Timeout) e2e slow',
      ].join('\n'),
    );
    expect(got.join('\n')).not.toContain('a missing gh');
    expect(got).toContain('113/117 Test #121: lib_test ....***Failed   15.50 sec');
    expect(got).toContain('121 - lib_test (Failed)');
    expect(got).toContain('122 - e2e/a paste (of megabytes) (Timeout) e2e slow');
  });

  test('a test ctest could not run is named, not hidden behind the tail', () => {
    const got = digest(
      [
        '  1/117 Test   #1: lol_e2e_tests_NOT_BUILT ...........***Not Run   0.00 sec',
        ...Array.from({ length: 20 }, (_, i) => `noise ${i}`),
        'The following tests FAILED:',
        '\t  1 - lol_e2e_tests_NOT_BUILT (Not Run)',
        'Errors while running CTest',
      ].join('\n'),
    );
    expect(got).toContain(
      '1/117 Test   #1: lol_e2e_tests_NOT_BUILT ...........***Not Run   0.00 sec',
    );
    expect(got).toContain('1 - lol_e2e_tests_NOT_BUILT (Not Run)');
    expect(got.join('\n')).not.toContain('noise');
  });

  test('CMake and ninja errors are diagnostics', () => {
    const got = digest(
      '-- noise\nCMake Error: CMake was unable to find a build program\nninja: error: loading build.ninja',
    );
    expect(got).toEqual([
      'CMake Error: CMake was unable to find a build program',
      'ninja: error: loading build.ninja',
    ]);
  });

  test('without a recognised line, the tail; colour codes stripped', () => {
    const lines = Array.from({ length: 30 }, (_, i) => `\x1b[1mline ${i}\x1b[0m`);
    const got = digest(lines.join('\n'));
    expect(got).toHaveLength(15);
    expect(got.at(-1)).toBe('line 29');
  });

  test('the caps bound memory on a huge log', () => {
    const lines = Array.from({ length: 5000 }, (_, i) => `src/x${i}.cpp:1:1: error: e${i}`);
    expect(digest(lines.join('\n'))).toHaveLength(60);
  });
});

describe('parseCcacheStats', () => {
  test('hits are direct + preprocessed; misses counted', () => {
    expect(
      parseCcacheStats('direct_cache_hit\t5\npreprocessed_cache_hit\t2\ncache_miss\t3\nfoo\t9\n'),
    ).toEqual({ hits: 7, misses: 3 });
  });
});

test("a CI step's share of the machine: busy time over all of it", () => {
  const core = (user: number, idle: number) => ({
    model: '',
    speed: 0,
    times: { user, nice: 0, sys: 10, idle, irq: 0 },
  });
  const before = machineCpu([core(100, 100), core(100, 100)]);
  const after = machineCpu([core(190, 110), core(150, 150)]);
  expect(cpuShare(before, after)).toBe(' at 70% cpu');
  expect(cpuShare(after, after)).toBe(''); // over before a tick of the clock
});

describe('Steps', () => {
  let root: string;
  let out: string[];
  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-steps-'));
    out = [];
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  const steps = (handler: Parameters<typeof fakeRunner>[0], env = {}) => {
    const fake = fakeRunner(handler);
    return {
      fake,
      steps: new Steps({ script: 'bin/t', root, run: fake.run, env, write: (t) => out.push(t) }),
    };
  };

  test('a red step prints the digest, names its log and exits 1', async () => {
    const { steps: s } = steps(() => ({ code: 3, stdout: 'noise\nsrc/x.cpp:3:7: error: boom\n' }));
    const error = await s.step('compile', ['ninja']).catch((e: unknown) => e);
    expect(error).toBeInstanceOf(ScriptExit);
    expect((error as ScriptExit).code).toBe(1);
    expect((error as ScriptExit).message).toContain(
      `bin/t: compile is red after 0s · log ${relative(root, s.logs)}/01-compile.log`,
    );
    expect(out.join('')).toContain('src/x.cpp:3:7: error: boom');
    expect(out.join('')).not.toContain('noise');
    expect(readFileSync(join(root, 'tmp/lol/t/last/01-compile.log'), 'utf8')).toContain('noise');
  });

  test('each run logs to its own dir, so a second run never truncates the first', () => {
    const a = steps(() => ({})).steps;
    const b = steps(() => ({})).steps;
    expect(a.logs).not.toBe(b.logs);
    expect(a.logs.startsWith(join(root, 'tmp/lol/t/'))).toBe(true);
  });

  test('a new run deletes the logs of one a day old, not of one that still writes', () => {
    const base = join(root, 'tmp/lol/t');
    const day = 86_400_000;
    const long = new Date(Date.now() - 3 * day);
    const name = (pid: number): string =>
      runName(Date.now() - 3 * day).replace(/-\d+-/, `-${pid}-`);
    const [ended, running, foreign] = [name(1), name(2), '2024-1215'];
    for (const dir of [ended, running, foreign]) {
      mkdirSync(join(base, dir, 'run'), { recursive: true });
      const logs = [`${dir}/run/01-soak.log`, `${dir}/run`, dir].map((p) => join(base, p));
      writeFileSync(logs[0] ?? '', 'x');
      for (const path of logs) utimesSync(path, long, long);
    }
    writeFileSync(join(base, running, 'run/01-soak.log'), 'a line of now');
    steps(() => ({}));
    const left = readdirSync(base).filter((n) => [ended, running, foreign].includes(n));
    expect(left.sort()).toEqual([foreign, running].sort());
  });

  test('a command that never started has no log: its stderr is the digest', async () => {
    const { steps: s } = steps(() => ({ code: 127, stderr: 'ninja: not found\n', noLog: true }));
    await s.step('build', ['ninja']).catch(() => undefined);
    expect(out.join('')).toContain('ninja: not found');
  });

  test('a step that exits 75 passes 75 through', async () => {
    const { steps: s } = steps(() => ({
      code: 75,
      stdout: 'bin/x: missing ninja: run bin/setup\n',
    }));
    const error = (await s.step('setup', ['x']).catch((e: unknown) => e)) as ScriptExit;
    expect(error.code).toBe(75);
    expect(error.message).toContain('refused to grade');
  });

  test('a step with a limit runs under timeout, outside the heavy queue wait, and says "timed out"', async () => {
    const { steps: s, fake } = steps(() => ({ code: 124 }), { GITHUB_ACTIONS: 'true' });
    const error = (await s
      .step('debug build', ['cmake', '--build'], { heavy: true, limitMs: 60 * 60_000 })
      .catch((e: unknown) => e)) as ScriptExit;
    expect(fake.calls[0]).toEqual(timeLimited(['cmake', '--build'], 60 * 60_000));
    expect(error.code).toBe(1);
    expect(error.message).toContain('debug build timed out after');
    expect(error.message).toContain('(limit 60 min)');
  });

  test('a step as in a small container: inside its limit, and what cannot be made here is said once', async () => {
    const { steps: s, fake } = steps(() => ({}));
    const path = process.env['PATH'];
    try {
      process.env['PATH'] = '/nonexistent'; // no python3
      for (const name of ['one', 'two'])
        await s.step(name, ['ctest'], { bareBox: true, limitMs: 60_000 });
    } finally {
      process.env['PATH'] = path;
    }
    const box = timeLimited(['sh', '-c', 'umask 077; exec "$@"', 'sh', 'ctest'], 60_000);
    expect(fake.calls).toEqual([box, box]);
    await s.summary('green');
    expect(out.join('').split('no parent that leaves the dead lying')).toHaveLength(2);
  });

  test("macOS has no timeout(1): the tests' own stands in", async () => {
    expect(timeLimited(['ninja'], 90_500, 'linux')).toEqual([
      'timeout',
      '-k',
      '30s',
      '91s',
      'ninja',
    ]);
    const [timeout = '', ...rest] = timeLimited(['ninja'], 90_500, 'darwin');
    expect(rest).toEqual(['-k', '30s', '91s', 'ninja']);
    // It is perl's, so what it does shows on Linux too: the exit code, late, and late for good.
    const code = async (...argv: string[]) =>
      await Bun.spawn([timeout, '-k', '1s', ...argv], { stderr: 'ignore' }).exited;
    expect(await code('9s', 'sh', '-c', 'exit 3')).toBe(3);
    expect(await code('1s', 'sleep', '9')).toBe(124);
    const began = performance.now();
    expect(await code('1s', 'sh', '-c', 'trap "" TERM; sleep 9 & wait; sleep 9')).toBe(137);
    expect(performance.now() - began).toBeLessThan(6000);
  });

  test('a step in a terminal shows how far it is, then leaves one line; to a pipe it is silent', async () => {
    // The command goes on when its first line was on the screen, however slow the machine is.
    const drew = join(root, 'drew');
    const command = `echo "[1/2] a.cpp"; until [ -e '${drew}' ]; do sleep 0.02; done; echo "[2/2] b.cpp"`;
    const said = async (columns: number): Promise<string> => {
      const text: string[] = [];
      const s = new Steps({
        script: 'bin/t',
        root,
        run,
        env: { LOL_LOGS: join(root, 'progress') },
        write: (t) => {
          text.push(t);
          if (t.includes('a.cpp')) writeFileSync(drew, '');
        },
        columns,
      });
      await s.step('build', ['sh', '-c', command]);
      return text.join('');
    };
    const drawn = (await said(80)).replaceAll('\r\x1b[K', '<');
    expect(drawn).toMatch(/^< {2}build \d+s · \[1\/2\] a\.cpp.*< {2}build \d+s\n$/);
    expect(await said(0)).toBe('');
    expect(readFileSync(join(root, 'progress/01-build.log'), 'utf8')).toContain('[2/2] b.cpp');
  });

  test('a step cut by Ctrl-C says nothing of red: main prints "interrupted" alone', async () => {
    const stop = new AbortController();
    const fake = fakeRunner(() => {
      stop.abort();
      return { code: 130, stdout: 'FAILED: a.o\n' };
    });
    const said: string[] = [];
    const s = new Steps({
      script: 'bin/t',
      root,
      run: fake.run,
      env: { LOL_LOGS: join(root, 'cut') },
      write: (t) => said.push(t),
      signal: stop.signal,
    });
    const error = (await s.step('build', ['ninja']).catch((e: unknown) => e)) as ScriptExit;
    expect(error.message).toBe('');
    expect(said.join('')).not.toContain('a.o');
  });

  test('heavy steps are queued through heavy on a shared box, not in CI', async () => {
    const shared = steps(() => ({}), {});
    await shared.steps.step('build', ['cmake', '--build'], { heavy: true });
    const ci = steps(() => ({}), {
      GITHUB_ACTIONS: 'true',
      GITHUB_STEP_SUMMARY: join(root, 'sum.md'),
    });
    ci.steps.note('a note before the first step');
    await ci.steps.step('build', ['cmake', '--build'], { heavy: true });
    await ci.steps.step('tests', ['ctest']);
    expect(line(ci.fake.calls[0] ?? [])).toBe('cmake --build');
    // Only in CI: on a shared box it would be everybody's.
    const summary = await ci.steps.summary('green');
    expect(summary).toMatch(/\(a note before the first step, build 0s( at \d+% cpu)?, tests 0s/);
    expect(await shared.steps.summary('green')).toContain('(build 0s)');
    const table = readFileSync(join(root, 'sum.md'), 'utf8').replace(/ at \d+% cpu/g, '');
    expect(table).toBe(
      '### bin/t\n\n| stage | result | time |\n| --- | --- | --- |\n| build | ok | 0s |\n| tests | ok | 0s |\n',
    );
    expect(out.join('')).toContain('::group::bin/t: build');
    // `heavy` exists only on some boxes: assert the shape, whichever this one is.
    const first = shared.fake.calls[0] ?? [];
    expect(line(first).endsWith('cmake --build')).toBe(true);
  });

  test('the summary is one line: verdict, steps, ccache, logs', async () => {
    let stats = 'direct_cache_hit\t10\ncache_miss\t5\n';
    const { steps: s } = steps((argv) => (argv[0] === 'ccache' ? { stdout: stats } : {}));
    await s.markCcache();
    await s.step('build', ['ninja']);
    s.note('tidy: nothing in scope');
    stats = 'direct_cache_hit\t13\ncache_miss\t6\n';
    const got = await s.summary('green', '262 tests');
    expect(got).toMatch(
      /^bin\/t: green in \d+s \(build 0s, tidy: nothing in scope\) · 262 tests · ccache 3\/4 hit \(75%\) · logs tmp\/lol\/t\/[0-9TZ]+-\d+-[0-9a-f]+\/$/,
    );
  });

  test('ctestResult reads the totals and the failed tests line by line', async () => {
    const file = join(root, 'ctest.log');
    writeFileSync(
      file,
      '90% tests passed, 1 tests failed out of 10\n\nThe following tests FAILED:\n\t  7 - store: opens (Failed)\nErrors while running CTest\n',
    );
    expect(await ctestResult(file)).toEqual({
      passed: '90% tests passed, 1 tests failed out of 10',
      failed: ['7 - store: opens (Failed)'],
    });
  });

  test('digestFile streams a log from disk', async () => {
    const file = join(root, 'x.log');
    writeFileSync(file, 'a\nFAILED: b.o\nc.cpp:1:1: error: d');
    expect(await digestFile(file)).toEqual([
      'failed to build (1):',
      '  b.o',
      'diagnostics:',
      'c.cpp:1:1: error: d',
    ]);
  });
});
