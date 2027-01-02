// bin/check's two entry points over a fake runner: which steps a scoped run takes for the paths
// it is given, what the full gate runs per stage, and the exit codes they end with.

import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { cpSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { availableParallelism, tmpdir } from 'node:os';
import { join } from 'node:path';
import { type Ctx, clangNote, full, type Stage, scoped, stagesFrom, syntaxOnly } from './check';
import { bareBox } from './lib/bare-box';
import { DEPS_RECORD } from './lib/cmake';
import { EXIT, type ScriptExit } from './lib/exit';
import { fakeRunner, type Handler } from './lib/fake-runner';
import { canFixAddresses, fixedAddresses } from './lib/fixed-addresses';
import { Git } from './lib/git';
import { Steps, timeLimited } from './lib/log';
import { PINNED_TOOLS, storedPath, type ToolName } from './lib/pinned-tools';
import { waitingJobs } from './lib/toolchain';
import { installGcc } from './syntax';

const repo = join(import.meta.dir, '..');
const logs = mkdtempSync(join(tmpdir(), 'lol-check-test-'));
afterAll(() => rmSync(logs, { recursive: true, force: true }));

// A checkout of its own with a toolchain that is there: the lint leg, which runs these tests, has
// no ninja and no vcpkg; and a run of this checkout may hold its build dirs' locks.
const sandbox = mkdtempSync(join(tmpdir(), 'lol-check-root-'));
const real = { PATH: process.env['PATH'], VCPKG_ROOT: process.env['VCPKG_ROOT'] };
const tool = (name: ToolName): string => storedPath(name, { LOL_TOOLS: join(sandbox, 'tools') });
beforeAll(() => {
  cpSync(join(repo, 'CMakePresets.json'), join(sandbox, 'CMakePresets.json'));
  for (const tool of ['vcpkg', 'cmake', 'ninja', 'python3'])
    writeFileSync(join(sandbox, tool), '#!/bin/sh\nexit 1\n', { mode: 0o755 });
  mkdirSync(join(sandbox, 'tools'));
  for (const name of Object.keys(PINNED_TOOLS)) writeFileSync(tool(name as ToolName), '');
  process.env['PATH'] = `${sandbox}:${real.PATH}`;
  process.env['VCPKG_ROOT'] = sandbox;
});
afterAll(() => {
  process.env['PATH'] = real.PATH;
  if (real.VCPKG_ROOT === undefined) delete process.env['VCPKG_ROOT'];
  else process.env['VCPKG_ROOT'] = real.VCPKG_ROOT;
  rmSync(sandbox, { recursive: true, force: true });
});

function ctx(handler: Handler, env: Record<string, string> = {}, root = repo) {
  const fake = fakeRunner(handler);
  // A held slot: the same commands on a box with `heavy` and on one without.
  const tools = join(sandbox, 'tools');
  const quiet = { LOL_LOGS: logs, ULTIMATE_HEAVY_HOLD: '/x', LOL_TOOLS: tools, ...env };
  const c: Ctx = {
    root,
    run: fake.run,
    steps: new Steps({ script: 'bin/check', root, run: fake.run, env: quiet, write: () => {} }),
    git: new Git(fake.run, root),
    env: quiet,
  };
  return { c, calls: fake.calls };
}

/** CI's compilers on PATH. Its GCC is the first choice wherever it is: with it here, no other one of
 * this machine counts. */
function ciCompilers(): void {
  for (const cxx of ['g++-14', 'clang++-19'])
    writeFileSync(join(sandbox, cxx), '#!/bin/sh\nexit 1\n', { mode: 0o755 });
}

const everyStep: Handler = (argv) => (argv[0] === 'git' ? { stdout: 'bin/check\n' } : {});
/** A step's command without the limit and the conditions it runs in, and which those are. */
function unwrap(argv: readonly string[]): {
  argv: readonly string[];
  boxed: boolean;
  fixed: boolean;
} {
  const limit = timeLimited([], 0);
  let inner = argv[0] === limit[0] ? argv.slice(limit.length) : argv;
  const without = (front: readonly string[]): boolean => {
    const there = front.length > 0 && front.every((word, i) => inner[i] === word);
    if (there) inner = inner.slice(front.length);
    return there;
  };
  const fixed = without(fixedAddresses([]));
  const boxed = without(bareBox([]));
  return { argv: inner, boxed, fixed };
}
const names = (calls: (readonly string[])[]): string[] =>
  calls.map((a) => unwrap(a).argv.slice(0, 2).join(' '));

describe('stagesFrom', () => {
  test('an unknown stage is a usage error, not skipped', () => {
    expect(() => stagesFrom('asan,nope', undefined)).toThrow('unknown stage nope');
  });
  test('--only and --skip keep the gate order', () => {
    expect(stagesFrom('tidy,format', undefined)).toEqual(['format', 'tidy']);
    expect(stagesFrom(undefined, 'asan,e2e,tidy,tsan,bench,web')).toEqual([
      'public-tree',
      'format',
      'scripts',
    ]);
  });
});

describe('scoped', () => {
  test('a red public tree is red, not a scoped pass', async () => {
    const { c } = ctx((argv) => (argv[0] === 'bin/check-public-tree' ? { code: 1 } : {}));
    const err = (await scoped(c, ['docs/idea/README.md']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.red);
  });

  test('prose builds nothing: the public tree and the tests that hold what it says, then 79', async () => {
    for (const path of ['.claude/README.md', '.dz/README.md', 'docs/idea/README.md', 'CLAUDE.md']) {
      const { c, calls } = ctx(everyStep);
      expect({ path, code: await scoped(c, [path]) }).toEqual({ path, code: EXIT.scoped });
      expect(names(calls)).toEqual(['bin/check-public-tree', 'bun install', 'bun test']);
    }
  });

  test('a path that is neither in the tree nor deleted in git is bad usage, not a pass', async () => {
    const { c, calls } = ctx((argv) =>
      argv[1] === 'cat-file' ? { code: 128 } : everyStep(argv, {}),
    );
    const err = (await scoped(c, ['nosuchfile.cpp']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.usage);
    expect(err.message).toContain('nosuchfile.cpp');
    expect(names(calls)).not.toContain('bin/check-public-tree');
  });

  test('a file deleted against the base still names its module: graded, 79', async () => {
    const deleted: Handler = (argv) =>
      argv[0] !== 'git'
        ? {}
        : argv.includes('--diff-filter=D')
          ? { stdout: 'docs/gone.md\0' }
          : { stdout: 'base\n' };
    const { c } = ctx(deleted);
    expect(await scoped(c, ['docs/gone.md'])).toBe(EXIT.scoped);
  });

  test('a src/lol change outside tooling checks the dependency rule before any build', async () => {
    const gone: Handler = (argv) =>
      argv[0] === 'git' && argv.includes('--diff-filter=D')
        ? { stdout: 'src/lol/net/gone.hpp\0' }
        : everyStep(argv, {});
    const { c, calls } = ctx(gone, {}, sandbox);
    // A deleted header: no format step, but its module's rule still holds.
    await scoped(c, [join(sandbox, 'src/lol/net/gone.hpp')]).catch(() => undefined);
    const steps = names(calls).filter((n) => !n.startsWith('git '));
    expect(steps.slice(0, 2)).toEqual(['bin/check-public-tree', 'bun scripts/deps.ts']);
  });

  test("a second GCC and CI's Clang read the touched files after the build; then the tests, and clang-tidy, the slowest, last", async () => {
    const net = [{ name: 'net: x', properties: [{ name: 'LABELS', value: ['net'] }] }];
    const file = join(sandbox, 'src/lol/net/x.cpp');
    for (const dir of ['src/lol/net', 'build/debug'])
      mkdirSync(join(sandbox, dir), { recursive: true });
    writeFileSync(file, '');
    writeFileSync(
      join(sandbox, 'build/debug/compile_commands.json'),
      JSON.stringify([{ directory: sandbox, file, command: `c++ -c ${file}` }]),
    );
    ciCompilers();
    const stepsFor = async (built: number): Promise<string[]> => {
      const answer: Handler = (argv) => {
        if (argv.includes('-dumpversion')) return { stdout: argv[0]?.split('-')[1] ?? '' };
        if (argv[0] === 'git') return { stdout: 'src/lol/net/x.cpp\0' };
        return argv.includes('--show-only=json-v1')
          ? { stdout: JSON.stringify({ tests: net }) }
          : {};
      };
      const { c, calls } = ctx(answer, { CXX: `g++-${built}` }, sandbox);
      expect(await scoped(c, [file])).toBe(EXIT.scoped);
      const ran = calls.filter((a) => !a.includes('--show-only=json-v1'));
      return names(ran).filter((n) => /^(cmake --build|bun|ctest|bin\/tidy)/.test(n));
    };
    const before = ['bun scripts/deps.ts', 'cmake --build'];
    const reads = 'bun scripts/syntax.ts';
    const after = ['ctest --preset', 'bin/tidy --preset'];
    expect(await stepsFor(16)).toEqual([...before, reads, reads, ...after]);
    // Built with CI's own GCC, which has read them already: Clang alone.
    expect(await stepsFor(14)).toEqual([...before, reads, ...after]);
  });

  test('tooling, a workflow too, runs the scripts stage: the tests, the rule, the workflow linters', async () => {
    for (const path of ['scripts/check.ts', '.github/workflows/pages.yml', 'ci/fuzz.sh']) {
      const { c, calls } = ctx(everyStep);
      expect({ path, code: await scoped(c, [path]) }).toEqual({ path, code: EXIT.scoped });
      const ran = names(calls);
      for (const step of ['bun install', 'bun x', 'bun test', 'bun scripts/deps.ts'])
        expect(ran).toContain(step);
      expect(ran).toContain(`${tool('actionlint')} bin/check`); // what the fake git lists
      expect(ran).toContain(`${tool('zizmor')} --offline`);
    }
  });

  test('a path under web/ is graded by web/ alone: its static steps, the tests it reaches', async () => {
    const answer: Handler = (argv) =>
      argv.includes('impact')
        ? {
            stdout: JSON.stringify({
              ok: true,
              data: { tests: [{ name: 'app.config.ts' }, { name: 'apps/web/api/a.live.test.ts' }] },
            }),
          }
        : everyStep(argv, {});
    const { c, calls } = ctx(answer);
    expect(await scoped(c, ['web/app.config.ts'])).toBe(EXIT.scoped);
    expect(calls.map((a) => a.join(' '))).toEqual([
      'bin/check-public-tree',
      'bun install --frozen-lockfile',
      'bun scripts/web-gate.ts --part typecheck,lint,boundaries,filesize,package-shape,errors',
      'bun run --silent x impact app.config.ts --json',
    ]);
  });

  test('without the workflow linters the scripts stage is refused before its tests run', async () => {
    const env = { LOL_TOOLS: join(sandbox, 'none') };
    const { c, calls } = ctx(everyStep, env); // whatever is on PATH reports no version
    const err = (await scoped(c, ['scripts/check.ts']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.refused);
    expect(err.message).toContain('actionlint');
    expect(err.message).toEndWith(': bin/setup');
    expect(names(calls)).not.toContain('bun test');
  });
});

describe('--syntax', () => {
  const files = ['src/a.cpp', 'src/a.hpp', 'src/new.hpp', 'a.md', 'cmake/pch.hpp'];
  /** build/debug as bin/test leaves it when it was built with `cxx`: it knows src/a.cpp alone. */
  function built(cxx: string): string {
    const root = mkdtempSync(join(sandbox, 'syntax-'));
    for (const dir of ['build/debug', 'src', 'cmake'])
      mkdirSync(join(root, dir), { recursive: true });
    writeFileSync(join(root, 'build/debug/CMakeCache.txt'), `CMAKE_CXX_COMPILER:FILEPATH=${cxx}\n`);
    writeFileSync(join(root, 'build/debug', DEPS_RECORD), 'a set\n');
    for (const f of files) writeFileSync(join(root, f), '');
    const file = join(root, 'src/a.cpp');
    const db = [{ directory: root, file, command: `${cxx} -c ${file}` }];
    writeFileSync(join(root, 'build/debug/compile_commands.json'), JSON.stringify(db));
    return root;
  }
  const answer: Handler = ([cxx = '', arg]) =>
    arg === '-dumpversion' ? { stdout: /-(\d+)$/.exec(cxx)?.[1] ?? '' } : {};

  /** What a run on `paths` ends with, says, and has the compilers read. */
  async function syntax(root: string, paths: readonly string[], red = false) {
    const child: Handler = (argv, o) =>
      red && argv[1] === 'scripts/syntax.ts' ? { code: 1 } : answer(argv, o);
    const { c, calls } = ctx(child, {}, root);
    const said: string[] = [];
    const steps = new Steps({
      script: 'bin/check',
      root,
      run: c.run,
      env: c.env,
      write: (t) => said.push(t),
    });
    const end = await syntaxOnly(
      { ...c, steps },
      paths.map((f) => join(root, f)),
    ).catch((e: ScriptExit) => e);
    const ran = calls.filter((a) => a[1] === 'scripts/syntax.ts');
    return {
      code: typeof end === 'number' ? end : end.code,
      why: typeof end === 'number' ? '' : end.message,
      said: said.join(''),
      compilers: ran.map((a) => a[2]),
      read: ran.map((a) => a.slice(4)),
      builds: new Set(ran.map((a) => a[3])),
    };
  }

  test('with a stage asked for or left out it is bad usage: 79 would stand for a stage nobody ran', () => {
    for (const stage of [
      ['--only', 'asan'],
      ['--skip', 'web'],
    ]) {
      const argv = ['bun', join(repo, 'scripts/check.ts'), '--syntax', ...stage, 'src/main.cpp'];
      const p = Bun.spawnSync(argv, { cwd: repo });
      expect({ stage, code: p.exitCode }).toEqual({ stage, code: EXIT.usage });
      expect(p.stderr.toString()).toContain('do not mix');
    }
  });

  test("the build's own GCC, the one nearest CI's and CI's Clang read the files; nothing builds or queues", async () => {
    ciCompilers();
    const read = async (cxx: string): Promise<(string | undefined)[]> => {
      const root = built(cxx);
      const r = await syntax(root, ['src/a.cpp', 'src/a.hpp', 'a.md']);
      expect(r.code).toBe(EXIT.scoped);
      expect(r.said).toContain('2 C++ file(s)');
      expect(r.builds).toEqual(new Set([join(root, 'build/debug')]));
      for (const files of r.read) expect(files).toEqual(['src/a.cpp', 'src/a.hpp']);
      return r.compilers;
    };
    expect(await read('/usr/bin/g++-16')).toEqual(['/usr/bin/g++-16', 'g++-14', 'clang++-19']);
    expect(await read('/usr/bin/g++-14')).toEqual(['/usr/bin/g++-14', 'clang++-19']);
    // A Clang's build had Linux's 64-bit types: it reads them again with a Mac's.
    expect(await read('/usr/bin/clang++-19')).toEqual(['g++-14', 'clang++-19']);
  });

  test('a file that no flags are known for is no pass: 75 names it, and the count leaves it out', async () => {
    ciCompilers();
    const root = built('/usr/bin/g++-14');
    const some = await syntax(root, ['src/new.hpp', 'cmake/pch.hpp']);
    expect(some.code).toBe(EXIT.refused);
    expect(some.why).toContain('cmake/pch.hpp');
    expect(some.why).not.toContain('new.hpp');
    // Included by nothing: read all the same, by each of the two.
    expect(some.read).toEqual([['src/new.hpp'], ['src/new.hpp']]);
    expect(some.said).toContain('1 C++ file(s)');
    const none = await syntax(root, ['cmake/pch.hpp']);
    expect({ code: none.code, compilers: none.compilers, said: none.said }).toEqual({
      code: EXIT.refused,
      compilers: [],
      said: '',
    });
    // What a compiler refused is the news, not what was not read.
    expect((await syntax(root, ['src/a.cpp', 'cmake/pch.hpp'], true)).code).toBe(EXIT.red);
  });

  test('refused without a build to take the flags from, or a GCC; no C++ file is bad usage', async () => {
    const root = built('/usr/bin/clang++-19');
    expect((await syntax(root, ['a.md'])).code).toBe(EXIT.usage);
    const path = process.env['PATH'];
    try {
      process.env['PATH'] = join(root, 'src'); // no compiler of this machine
      const bare = await syntax(root, ['src/a.cpp']);
      expect(bare).toMatchObject({ code: EXIT.refused, compilers: [] });
      expect(bare.why).toContain(`--syntax needs a GCC: ${installGcc()}`);
      // No Clang is no refusal: what it would have read is CI's to find, and the summary says so.
      const noClang = await syntax(built('/usr/bin/g++-14'), ['src/a.cpp']);
      expect(noClang).toMatchObject({ code: EXIT.scoped, compilers: ['/usr/bin/g++-14'] });
      expect(noClang.said).toContain('no clang++-19 here');
    } finally {
      process.env['PATH'] = path;
    }
    for (const gone of ['build/debug/compile_commands.json', 'build']) {
      rmSync(join(root, gone), { recursive: true });
      const r = await syntax(root, ['src/a.cpp']);
      expect(r.code).toBe(EXIT.refused);
      expect(r.why).toContain('bin/test');
    }
  });
});

describe('full', () => {
  const listing = JSON.stringify({
    tests: [
      { name: 'net: a', command: ['/b/lol_tests', 'net: a'] },
      {
        name: 'net: b',
        command: ['/b/lol_tests', 'net: b'],
        properties: [{ name: 'LABELS', value: ['net', 'slow'] }],
      },
      {
        name: 'net: every seed',
        command: ['/b/lol_tests', 'net: every seed'],
        properties: [{ name: 'LABELS', value: ['net', 'nightly', 'slow'] }],
      },
      { name: 'canary', command: ['/b/canary'] },
      { name: 'e2e/one', command: ['/b/lol_e2e_tests', 'one'] },
    ],
  });

  /** The steps the stages run after the toolchain probe, each as one line, with its TMPDIR. */
  async function stepsOf(stages: Stage[], env: Record<string, string> = {}, red = '') {
    const ran: {
      line: string;
      boxed: boolean;
      fixed: boolean;
      tmp: string | undefined;
      tmpThere: boolean;
      cxx: string | undefined;
    }[] = [];
    const answer: Handler = (argv, o) => {
      const { argv: words, boxed, fixed } = unwrap(argv);
      const line = words.join(' ');
      if (line.includes('--show-only')) return { stdout: listing };
      if (!/^(cmake|ctest|bun|bench|bin)\b/.test(line)) return {};
      const tmp = o.env?.['TMPDIR'];
      const tmpThere = tmp !== undefined && existsSync(tmp);
      ran.push({ line, boxed, fixed, tmp, tmpThere, cxx: o.env?.['CXX'] });
      return red !== '' && line.includes(red) ? { code: 1 } : {};
    };
    const held = { CXX: 'g++-14', LOL_JOBS: '1' };
    const { c } = ctx(answer, { ...held, ...env }, sandbox);
    const code = await full(c, stages).catch((e: ScriptExit) => e.code);
    return { code, ran, lines: ran.map((r) => r.line) };
  }

  test('asan builds everything and leaves the e2e suite to its own stage, on the same build', async () => {
    const { code, lines } = await stepsOf(['asan', 'e2e']);
    expect(code).toBe(EXIT.ok);
    expect(lines).toEqual([
      'cmake --preset asan --log-level=WARNING',
      'cmake --build --preset asan -- -k 0',
      'ctest --preset asan -j 1 -E ^e2e/ -LE ^nightly$ --no-tests=error',
      'ctest --preset asan -j 1 -R ^e2e/ -E _NOT_BUILT$ --no-tests=error',
    ]);
  });

  test('the end-to-end suite and TSan run more cases at once than cores, the unit tests do not', async () => {
    const { lines } = await stepsOf(['asan', 'e2e', 'tsan'], { LOL_JOBS: '' });
    const cores = availableParallelism();
    const waiting = waitingJobs({}, cores);
    expect(lines.filter((l) => l.startsWith('ctest')).map((l) => /-j \d+/.exec(l)?.[0])).toEqual([
      `-j ${cores}`,
      `-j ${waiting}`,
      `-j ${waiting}`,
    ]);
  });

  // Failure first (#227): red on machines whose first process waits for no orphan, or whose umask is
  // 077, and green in CI, which had neither.
  test("GCC's tests, the scripts' and the evals' run as in a small container, Clang's and TSan's do not", async () => {
    const boxed = async (stages: Stage[], env: Record<string, string> = {}): Promise<string[]> =>
      (await stepsOf(stages, env)).ran.filter((r) => r.boxed).map((r) => r.line);
    const all: Stage[] = ['scripts', 'asan', 'e2e', 'tsan', 'bench'];
    const always = [
      expect.stringMatching(/^bun test .* scripts$/),
      expect.stringMatching(/^bun scripts\/eval-tests.ts$/),
    ];
    const cases = expect.stringMatching(/^ctest --preset asan /);
    expect(await boxed(all)).toEqual([always[0], cases, cases, always[1]]);
    expect(await boxed(all, { CXX: 'clang++-19', CC: 'clang-19' })).toEqual(always);
    // CI's way to run them, with the rest that goes through ctest.
    expect(await boxed(['asan'], { LOL_TEST_SHARDS: '12' })).toEqual([
      expect.stringContaining('scripts/shard-run.ts 12 '),
      cases,
    ]);
  });

  // Failure first: on a kernel that spreads programs wide, no TSan test GCC 14 built got past its start.
  test.if(canFixAddresses())("GCC's TSan tests alone run at fixed addresses", async () => {
    const placed = async (env: Record<string, string> = {}): Promise<string[]> =>
      (await stepsOf(['asan', 'e2e', 'tsan'], env)).ran.filter((r) => r.fixed).map((r) => r.line);
    expect(await placed()).toEqual([expect.stringMatching(/^ctest --preset tsan /)]);
    expect(await placed({ CXX: 'clang++-19', CC: 'clang-19' })).toEqual([]);
    expect(await placed({ CXX: '/opt/clang-tools/bin/g++-14' })).toHaveLength(1);
  });

  test('e2e alone (the nightly gcc leg) builds only what the suite runs', async () => {
    const { lines } = await stepsOf(['e2e']);
    expect(lines[1]).toBe('cmake --build --preset asan --target lol lol_e2e_tests -- -k 0');
    expect(lines).toHaveLength(3);
  });

  test('with shards: the unit cases go to the shard runner, the rest to ctest, no e2e case', async () => {
    const { lines } = await stepsOf(['asan'], { LOL_TEST_SHARDS: '12' });
    expect(lines[2]).toMatch(/scripts\/shard-run.ts 12 \/b\/lol_tests 2 1$/);
    expect(lines[3]).toBe('ctest --preset asan -j 1 -I 0,0,0,4');
  });

  test("CI's nightly and a run by hand add the [nightly] cases, with shards and without", async () => {
    for (const GITHUB_EVENT_NAME of ['schedule', 'workflow_dispatch']) {
      const all = await stepsOf(['asan'], { GITHUB_EVENT_NAME });
      expect(all.lines[2]).toBe('ctest --preset asan -j 1 -E ^e2e/ --no-tests=error');
      const shards = await stepsOf(['asan'], { GITHUB_EVENT_NAME, LOL_TEST_SHARDS: '12' });
      expect(shards.lines[2]).toMatch(/shard-run.ts 12 \/b\/lol_tests 3 2 --nightly$/);
    }
  });

  test('tsan takes the [concurrency] and e2e labels, but the long soak and what is nightly', async () => {
    const pr = await stepsOf(['tsan']);
    expect(pr.lines.at(-1)).toContain(' -L concurrency|e2e -LE ^(soak|nightly)$ ');
    const nightly = await stepsOf(['tsan'], { GITHUB_EVENT_NAME: 'schedule' });
    expect(nightly.lines.at(-1)).toContain(' -L concurrency|e2e -LE ^soak$ ');
  });

  test("the tests' TMPDIR is there while they run and gone after, red or green", async () => {
    for (const red of ['', '-R ^e2e/']) {
      const { code, ran } = await stepsOf(['asan', 'e2e'], {}, red);
      expect(code).toBe(red === '' ? EXIT.ok : EXIT.red);
      const tests = ran.filter((r) => r.line.startsWith('ctest'));
      expect(tests.every((t) => t.tmpThere)).toBe(true);
      expect(new Set(tests.map((t) => t.tmp)).size).toBe(1); // one directory per run
      expect(existsSync(tests[0]?.tmp ?? '')).toBe(false);
      expect(ran.filter((r) => r.line.startsWith('cmake')).every((r) => r.tmp === undefined)).toBe(
        true,
      );
    }
  });

  // Failure first: with no CXX set, the harness was compiled by the box's own c++, GCC 13: no <print>.
  test.if(process.platform === 'linux')(
    'bench compiles its harness with the compiler the gate found, alone or after a build',
    async () => {
      ciCompilers();
      for (const stages of [['bench'], ['tsan', 'bench']] satisfies Stage[][]) {
        const { code, ran } = await stepsOf(stages, { CXX: '' });
        expect(code).toBe(EXIT.ok);
        expect(ran.find((r) => r.line === 'bench/selftest')?.cxx).toBe('g++-14');
      }
    },
  );

  test('bench alone queues once, for both its steps', async () => {
    const heavy = join(sandbox, 'fake-heavy');
    writeFileSync(heavy, '#!/bin/sh\nshift 2\nULTIMATE_HEAVY_HOLD=/slot "$@"\n', { mode: 0o755 });
    const slots: Record<string, string | undefined> = {};
    const env: Record<string, string | undefined> = { LOL_LOGS: logs };
    const { c } = ctx((argv) => {
      slots[argv.at(-1) ?? ''] = env['ULTIMATE_HEAVY_HOLD'];
      return {};
    });
    const steps = new Steps({
      script: 'bin/check',
      root: sandbox,
      run: c.run,
      env,
      write: () => {},
    });
    const queue = { heavy, which: () => heavy };
    expect(await full({ ...c, root: sandbox, steps, env, queue }, ['bench'])).toBe(EXIT.ok);
    expect(slots).toMatchObject({ 'bench/selftest': '/slot', 'scripts/eval-tests.ts': '/slot' });
  });

  test('the stages selected, in order, and 0', async () => {
    const { c, calls } = ctx(everyStep);
    expect(await full(c, ['public-tree'])).toBe(EXIT.ok);
    expect(calls.map((a) => a.join(' '))).toEqual([
      'bin/check-public-tree --self-test',
      'bin/check-public-tree',
    ]);
  });

  test('a part of the web gate is refused before any stage when it cannot be graded', async () => {
    const { c, calls } = ctx((argv) => (argv[0] === 'docker' ? { code: 1 } : {}), {
      LOL_WEB_PART: 'live',
    });
    const err = (await full(c, ['public-tree', 'web']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.refused);
    expect(names(calls)).toEqual(['docker info']);
  });

  test('a bad LOL_TIDY_SHARD is refused before anything runs', async () => {
    const { c, calls } = ctx(everyStep, { LOL_TIDY_SHARD: '5/4' });
    const err = (await full(c, ['public-tree']).catch((e) => e)) as ScriptExit;
    expect(err.code).toBe(EXIT.usage);
    expect(calls).toEqual([]);
  });
});

test('a Clang build says in the summary that the GCC-only warnings are graded elsewhere', async () => {
  const said: string[] = [];
  const fake = fakeRunner(() => ({}));
  const c: Ctx = {
    root: repo,
    run: fake.run,
    steps: new Steps({
      script: 'bin/check',
      root: repo,
      run: fake.run,
      env: { LOL_LOGS: logs },
      write: (t) => said.push(t),
    }),
    git: new Git(fake.run, repo),
    env: {},
  };
  clangNote(c, 'clang++-19');
  clangNote(c, 'g++-14');
  await c.steps.summary('green');
  expect(said.join('')).toContain('built with clang++-19: GCC-only warnings are graded by');
  expect(said.join('')).not.toContain('g++-14');
});
