import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  chmodSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  realpathSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { compileEntries } from './lib/cmake';
import type { ScriptExit } from './lib/exit';
import { type FakeReply, fakeRunner, type Handler } from './lib/fake-runner';
import { TIDY_MAJOR } from './lib/llvm';
import { tryLock } from './lib/lock';
import { Files, TICK_MS, TidyCache, words } from './lib/tidy-cache';
import { filter, judge } from './lib/tidy-judge';
import { type Lint, type LintDeps, lint, report, selfTest, takeTurn, tidy } from './tidy';

const asio = (root: string, check = 'clang-analyzer-core.CallAndMessage'): string =>
  `${root}/build/vcpkg_installed/x64-linux/include/boost/asio/impl/awaitable.hpp:179:9: error: Called C++ object pointer is uninitialized [${check},-warnings-as-errors]\n`;
const ours =
  '/r/src/lol/a.cpp:3:1: error: Dereference of null pointer [clang-analyzer-core.NullDereference,-warnings-as-errors]\n';

describe('the third-party filter', () => {
  test('drops the asio false positive with its notes, keeps ours with its own', () => {
    const note = '/r/src/lol/a.cpp:9:2: note: Calling here\n  code\n';
    const got = filter(`${asio('/r')}${note}${ours}${note}`, '/r');
    expect(got).toEqual({ log: `${ours}${note}`, errors: 1, dropped: 1 });
  });

  test('drops the catch2 one', () => {
    const log =
      '/v/include/catch2/catch_test_macros.hpp:1:2: error: The value is out of range [clang-analyzer-optin.core.EnumCastOutOfRange,-warnings-as-errors]\n';
    expect(filter(log, '/r')).toEqual({ log: '', errors: 0, dropped: 1 });
  });

  test('another check in an asio header, or the same one in a file of ours, stays an error', () => {
    expect(filter(asio('/r', 'bugprone-use-after-move'), '/r').errors).toBe(1);
    const mine = asio('/r').replace('/r/build/vcpkg_installed/x64-linux', '/r/src');
    expect(filter(mine, '/r')).toMatchObject({ errors: 1, dropped: 0 });
  });

  test("a dropped finding does not swallow clang-tidy's tally or a failure to process", () => {
    const log = `${asio('/r')}2 warnings generated.\nError while processing /r/src/lol/a.cpp.\n`;
    expect(filter(log, '/r')).toEqual({
      log: '2 warnings generated.\nError while processing /r/src/lol/a.cpp.\n',
      errors: 1,
      dropped: 1,
    });
    expect(filter(`${asio('/r')}Error while processing /r/x.cpp.\n`, '/r').errors).toBe(1);
  });
});

describe('judge: clean only when clang-tidy ran to completion', () => {
  test('exit 0; or exit 1 with nothing but dropped findings', () => {
    expect(judge(0, 'w', '/r')).toEqual({ clean: true, log: 'w', dropped: 0 });
    expect(judge(1, asio('/r'), '/r')).toEqual({ clean: true, log: '', dropped: 1 });
  });

  test('one kept error, a silent failure, a crash after a dropped finding: red', () => {
    expect(judge(1, asio('/r') + ours, '/r').clean).toBe(false);
    expect(judge(1, '', '/r').clean).toBe(false);
    for (const code of [2, 124, 130, 137, 139])
      expect(judge(code, asio('/r'), '/r').clean).toBe(false);
  });
});

let root: string;
beforeEach(() => {
  root = realpathSync(mkdtempSync(join(tmpdir(), 'lol-tidy-test-')));
});
afterEach(() => rmSync(root, { recursive: true, force: true }));

const put = (path: string, text: string): void => {
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, text);
};

/** A clang-tidy that finds the self-test's planted error unless a NOLINT hides it. */
const honest: Handler = (argv, options) => {
  if (argv.includes('-MF')) return { code: 1 };
  const canary = argv.find((a) => a.endsWith('src/canary.cpp'));
  if (canary === undefined) return {};
  const path = resolve(options.cwd ?? '/', canary);
  return readFileSync(path, 'utf8').includes('NOLINT')
    ? {}
    : { code: 1, stdout: `${path}:1:32: error: Dereference [clang-analyzer-core]\n` };
};

/** A checkout whose clang-tidy answers `reply` for a file; `during` runs while it analyses. */
async function checkout(
  names: readonly string[],
  reply: (file: string) => FakeReply,
  during: (file: string) => void = () => undefined,
) {
  const build = join(root, 'build/debug');
  const header = join(root, 'src/lol/h.hpp');
  put(header, 'int h();\n');
  put(join(root, 'llvm/clang-tidy'), 'program');
  const source = (name: string) => join(root, 'src/lol', name);
  const entries = names.map((name) => {
    put(source(name), `int ${name.replace('.', '_')}; // NOLINT\n`);
    return { directory: build, file: source(name), command: `g++ -c "${source(name)}"` };
  });
  put(join(build, 'compile_commands.json'), JSON.stringify(entries));
  const tidied: string[] = [];
  const { run } = fakeRunner((argv) => {
    const deps = argv.indexOf('-MF');
    if (deps !== -1) {
      const file = argv.find((a) => a.endsWith('.cpp')) ?? '';
      writeFileSync(
        argv[deps + 1] ?? '',
        `x: ${[file, header].map((f) => f.replaceAll(' ', '\\ ')).join(' ')}\n`,
      );
      writeFileSync(argv[argv.lastIndexOf('-o') + 1] ?? '', 'text\n');
      return {};
    }
    const file = (argv.at(-1) ?? '').replace('src/lol/', '');
    tidied.push(file);
    during(file);
    const answer = reply(file);
    return { ...answer, stderr: `. ${header}\n${answer.stderr ?? ''}` };
  });
  const deps: LintDeps = {
    run,
    root,
    build,
    tool: 'clang-tidy',
    toolFiles: [join(root, 'llvm/clang-tidy')],
    cache: new TidyCache(join(root, 'cache')),
    seen: new Files(),
    env: {},
    jobs: 2,
  };
  const files = new Map(names.map((n, i) => [`src/lol/${n}`, entries.slice(i, i + 1)]));
  await Bun.sleep(TICK_MS + 20); // older than a timestamp tick, as a checkout is
  return { grade: () => lint(files, deps), files, tidied, source, header, deps };
}

const flags = (done: readonly Lint[]) => done.map((l) => [l.clean, l.cached]);

describe('lint', () => {
  test('a clean file is analysed once; the second run repeats its output, in the given order', async () => {
    const warning = `${root}/src/lol/b.cpp:1:5: warning: not gating [readability-x]\n`;
    const c = await checkout(['b.cpp', 'a.cpp'], (f) =>
      f === 'b.cpp' ? { stdout: warning, stderr: '1 warning generated.\n' } : {},
    );
    const first = await c.grade();
    expect(first.map((l) => [l.file, l.log, l.unkept])).toEqual([
      ['src/lol/b.cpp', `${warning}1 warning generated.\n`, undefined],
      ['src/lol/a.cpp', '', undefined],
    ]);
    expect(flags(first)).toEqual([
      [true, false],
      [true, false],
    ]);
    const second = await c.grade();
    expect(second.map((l) => l.log)).toEqual(first.map((l) => l.log));
    expect(flags(second)).toEqual([
      [true, true],
      [true, true],
    ]);
    expect(c.tidied.length).toBe(2);
  });

  test('a removed NOLINT is analysed again', async () => {
    const c = await checkout(['a.cpp'], () => ({}));
    await c.grade();
    put(c.source('a.cpp'), 'int a_cpp;\n');
    expect(flags(await c.grade())).toEqual([[true, false]]);
  });

  test('red is never kept: findings, a crash, a kill; the clean file beside it is', async () => {
    for (const bad of [{ code: 1, stdout: ours }, { code: 139 }, { code: 124 }]) {
      rmSync(join(root, 'cache'), { recursive: true, force: true });
      const c = await checkout(['bad.cpp', 'good.cpp'], (f) => (f === 'bad.cpp' ? bad : {}));
      await c.grade();
      expect(flags(await c.grade())).toEqual([
        [false, false],
        [true, true],
      ]);
      expect(readdirSync(join(root, 'cache'), { recursive: true }).length).toBe(2); // dir, entry
    }
  });

  test('a file whose only errors were dropped is kept, with their number', async () => {
    const c = await checkout(['a.cpp'], () => ({ code: 1, stdout: asio(root) }));
    await c.grade();
    expect(await c.grade()).toMatchObject([{ clean: true, cached: true, dropped: 1 }]);
  });

  test('a source edited while it is analysed: graded, not kept', async () => {
    const c = await checkout(
      ['a.cpp'],
      () => ({}),
      () => put(join(root, 'src/lol/h.hpp'), 'int h(); // edited\n'),
    );
    expect((await c.grade())[0]?.unkept).toContain('changed meanwhile');
    expect(existsSync(join(root, 'cache'))).toBe(false);
  });

  test('the cache never makes a run red: no preprocessor, no tool identity, no room', async () => {
    const c = await checkout(['a.cpp'], () => ({}));
    const broken = fakeRunner((argv) => (argv.includes('-MF') ? { code: 1 } : {}));
    const files = new Map([['src/lol/a.cpp', [{ directory: root, file: c.source('a.cpp') }]]]);
    const runs = [
      await lint(files, { ...c.deps, run: broken.run }),
      await lint(files, { ...c.deps, toolFiles: [] }),
    ];
    put(join(root, 'cache'), 'not a directory');
    runs.push(await c.grade());
    for (const [done] of runs) {
      expect(done).toMatchObject({ clean: true, cached: false });
      expect(done?.unkept).toBeDefined();
    }
  });

  test('clang-tidy runs the commands of the key, from a database of its own', async () => {
    const c = await checkout(['a.cpp'], () => ({}));
    let seen = '';
    const { run } = fakeRunner((argv, options) => {
      if (argv.includes('-MF')) return { code: 1 };
      seen = readFileSync(
        join(argv[argv.indexOf('-p') + 1] ?? '', 'compile_commands.json'),
        'utf8',
      );
      expect(options.cwd).toBe(root);
      return {};
    });
    const entry = { directory: root, file: c.source('a.cpp'), command: 'g++ -DONE -o one.o' };
    // The same file in a second target, with the same flags: analysed once.
    const again = { ...entry, command: 'g++ -DONE -o two.o' };
    await lint(new Map([['src/lol/a.cpp', [entry, again]]]), { ...c.deps, run });
    expect(JSON.parse(seen)).toEqual([entry]);
  });

  test('the largest file is started first, and the answers come in the order asked', async () => {
    const c = await checkout(['a.cpp', 'b.cpp', 'long_one.cpp'], (file) => ({
      code: 0,
      stdout: `${file} read\n`,
    }));
    put(c.source('long_one.cpp'), 'int x;\n'.repeat(500));
    const done = await lint(c.files, { ...c.deps, jobs: 1 });
    expect(c.tidied[0]).toBe('long_one.cpp');
    expect(done.map((l) => l.file.slice(8))).toEqual(['a.cpp', 'b.cpp', 'long_one.cpp']);
  });

  test('a runner that throws ends the run and leaves no scratch directory', async () => {
    const c = await checkout(['a.cpp', 'b.cpp', 'c.cpp'], () => {
      throw new Error('no more processes');
    });
    const saved = process.env['TMPDIR'];
    process.env['TMPDIR'] = join(root, 'tmp');
    mkdirSync(join(root, 'tmp'));
    try {
      const error = await c.grade().catch((e: unknown) => e);
      expect(String(error)).toContain('no more processes');
      expect(readdirSync(join(root, 'tmp'))).toEqual([]);
      expect(c.tidied.length).toBeLessThan(3); // no new one starts after the failure
    } finally {
      if (saved === undefined) delete process.env['TMPDIR'];
      else process.env['TMPDIR'] = saved;
    }
  });
});

describe('the turn', () => {
  test('all in the cache: none is asked for; one file that is not: one, before its analysis', async () => {
    const c = await checkout(['a.cpp', 'b.cpp'], () => ({}));
    const seen: number[] = [];
    const turn = async (): Promise<void> => {
      seen.push(c.tidied.length);
    };
    const deps = { ...c.deps, turn };
    await lint(c.files, deps);
    expect(seen).toEqual([0]);
    expect(flags(await lint(c.files, deps))).toEqual([
      [true, true],
      [true, true],
    ]);
    expect(seen).toEqual([0]);
  });

  /** bin/tidy on a checkout with two files, on a box without `heavy`; `during` holds an analysis. */
  async function command(during: () => Promise<void>) {
    const c = await checkout(['a.cpp', 'b.cpp'], () => ({}));
    const tool = join(root, 'llvm/clang-tidy-22');
    put(tool, '\x7fELF');
    let analysed = 0;
    const said: string[] = [];
    const runner: LintDeps['run'] = async (argv, options) => {
      if (argv[0] === 'ldd') return { ...(await c.deps.run(argv)), stdout: 'statically linked' };
      if (argv.some((a) => a.includes('canary'))) return fakeRunner(honest).run(argv, options);
      if (argv[0] === tool) {
        analysed += 1;
        await during();
      }
      return c.deps.run(argv, options);
    };
    const start = (env: Record<string, string> = {}) =>
      tidy(['--preset', 'debug', ...c.files.keys()], {
        root,
        run: runner,
        env: { XDG_CACHE_HOME: join(root, 'xdg'), LOL_JOBS: '2', ...env },
        which: (name) => (name === 'heavy' ? null : tool),
        queue: { say: (text) => said.push(text) },
      });
    return { start, said, analysed: () => analysed };
  }

  test('two runs at once: the second says whom it waits for, then takes the results of the first', async () => {
    let open = (): void => undefined;
    const gate = new Promise<void>((resolve) => {
      open = resolve;
    });
    const c = await command(() => gate);
    const first = c.start();
    while (c.analysed() < 2) await Bun.sleep(1);
    const second = c.start();
    while (c.said.length === 0) await Bun.sleep(1);
    expect(c.said).toEqual([`waiting for bin/tidy (pid ${process.pid}) in ${root} to end`]);
    expect(c.analysed()).toBe(2);
    open();
    expect(await Promise.all([first, second])).toEqual([0, 0]);
    expect(c.analysed()).toBe(2);
    // All in the cache by now: not even a held lock keeps it waiting.
    using _held = tryLock(join(root, 'xdg/lol-tidy.lock'));
    expect(await c.start()).toBe(0);
    expect(c.said.length).toBe(1);
  });

  test("in bin/check's slot, or on a CI runner: no second turn", async () => {
    using _held = tryLock(join(root, 'xdg/lol-tidy.lock'));
    for (const env of [{ ULTIMATE_HEAVY_HOLD: '/slot' }, { GITHUB_ACTIONS: 'true' }]) {
      rmSync(join(root, 'xdg/lol-tidy'), { recursive: true, force: true });
      const c = await command(async () => undefined);
      expect(await c.start(env)).toBe(0);
      expect({ analysed: c.analysed(), said: c.said }).toEqual({ analysed: 2, said: [] });
    }
  });

  test('on a box with heavy: its slot, held until the run ends', async () => {
    const heavy = join(root, 'heavy');
    put(heavy, `#!/bin/sh\nshift 2\nULTIMATE_HEAVY_HOLD=/ledger/1 "$@"\n`);
    chmodSync(heavy, 0o755);
    const env: Record<string, string | undefined> = { XDG_CACHE_HOME: join(root, 'xdg') };
    const turn = await takeTurn(root, {
      label: 'bin/tidy',
      env,
      say: () => undefined,
      which: () => heavy,
      heavy,
    });
    expect(env['ULTIMATE_HEAVY_HOLD']).toBe('/ledger/1');
    expect(existsSync(join(root, 'xdg/lol-tidy.lock'))).toBe(false);
    turn[Symbol.dispose]();
    expect(env['ULTIMATE_HEAVY_HOLD']).toBeUndefined();
  });
});

describe('the self-test', () => {
  const deps = { tool: 'clang-tidy', toolFiles: [], seen: new Files(), env: {}, jobs: 1 };

  test('a cache that cannot work here is said, never red', async () => {
    expect(await selfTest({ ...deps, run: fakeRunner(honest).run })).toBe(true);
  });

  test('a TMPDIR with a space: the planted file is still found', async () => {
    const saved = process.env['TMPDIR'];
    process.env['TMPDIR'] = join(root, 'a b');
    mkdirSync(join(root, 'a b'));
    // Like clang-tidy: the file is the one the database's command names.
    const asked = fakeRunner((argv, options) => {
      const at = argv.indexOf('-p');
      if (at !== -1) {
        const db = readFileSync(join(argv[at + 1] ?? '', 'compile_commands.json'), 'utf8');
        const [entry] = JSON.parse(db) as { command?: string; arguments?: string[] }[];
        const named = (entry?.arguments ?? words(entry?.command ?? '')).at(-1) ?? '';
        if (!existsSync(named)) return { code: 1, stdout: `error: no such file: '${named}'\n` };
      }
      return honest(argv, options);
    });
    try {
      expect(await selfTest({ ...deps, run: asked.run })).toBe(true);
    } finally {
      if (saved === undefined) delete process.env['TMPDIR'];
      else process.env['TMPDIR'] = saved;
    }
  });

  test('a clang-tidy that finds nothing is red', async () => {
    expect(await selfTest({ ...deps, run: fakeRunner(() => ({})).run })).toBe(false);
  });
});

describe('report', () => {
  const row = (file: string, over: Partial<Lint> = {}): Lint => ({
    file,
    code: 0,
    cached: false,
    clean: true,
    log: '',
    dropped: 0,
    ...over,
  });
  const told = (done: readonly Lint[]) => {
    const lines: string[] = [];
    return { code: report(done, (t) => lines.push(t)), lines };
  };

  test('clean: how many came from the cache', () => {
    expect(told([row('a', { cached: true }), row('b'), row('c', { cached: true })])).toEqual({
      code: 0,
      lines: ['2 cached, 1 tidied'],
    });
  });

  test('red names each file; dropped findings and unkept results are said', () => {
    const done = [
      row('a', { clean: false, code: 1 }),
      row('b', { dropped: 2 }),
      row('c', { unkept: 'why' }),
      row('d', { unkept: 'why' }),
    ];
    expect(told(done)).toEqual({
      code: 1,
      lines: [
        'a is red (clang-tidy exit 1)',
        'dropped 2 clang-analyzer finding(s) located in third-party headers',
        'clean but not cached (why): c d',
        '0 cached, 4 tidied, 1 red',
      ],
    });
  });
});

describe('the command line', () => {
  const which = (name: string) => (name === 'clang-tidy-22' ? '/nowhere/clang-tidy-22' : null);
  const exit = async (...argv: string[]): Promise<ScriptExit> => {
    const { run } = fakeRunner(() => undefined);
    const got = await tidy(argv, { root, run, env: { XDG_CACHE_HOME: root }, which }).catch(
      (e: unknown) => e,
    );
    return got as ScriptExit;
  };

  test('bad usage is 64, before any tool runs', async () => {
    expect((await exit('--al')).code).toBe(64);
    expect((await exit('-x')).code).toBe(64);
    expect((await exit('--preset')).code).toBe(64);
    const absent = await exit('src/nope.cpp'); // as bin/check answers, not 75: nothing is missing here
    expect(absent.code).toBe(64);
    expect(absent.message).toContain('src/nope.cpp: no such file');
  });

  test('no compile database is 75, with the line that makes one', async () => {
    put(join(root, 'src/a.cpp'), '');
    const got = await exit('--preset', 'asan', 'src/a.cpp');
    expect(got.code).toBe(75);
    expect(got.message).toContain('cmake --preset asan');
  });

  test('with a database: no files, or files and --all, is 64; a file it lacks is 75', async () => {
    put(join(root, 'build/debug/compile_commands.json'), '[]');
    put(join(root, 'src/a.cpp'), '');
    expect((await exit()).code).toBe(64);
    expect((await exit('--all', 'src/a.cpp')).code).toBe(64);
    const got = await exit('src/a.cpp');
    expect(got.code).toBe(75);
    expect(got.message).toContain('src/a.cpp is not in build/debug/compile_commands.json');
    expect(got.message).toContain('cmake --preset debug');
  });

  test('the default build files are made when they are missing or lack a file, once', async () => {
    const at = join(root, 'src/new.cpp');
    put(at, '');
    let made = 0;
    const linted: string[] = [];
    const lintNew = (argv: string[], holds: string) => {
      const { run } = fakeRunner((command, options) => {
        if (command.includes('--quiet')) linted.push(command.at(-1) ?? '');
        return command.includes('--version')
          ? { stdout: `LLVM version ${TIDY_MAJOR}.1.0\n` }
          : honest(command, options);
      });
      const configure = async (): Promise<void> => {
        made += 1;
        const entries = holds === '' ? [] : [{ directory: root, file: holds, command: 'g++' }];
        put(join(root, 'build/debug/compile_commands.json'), JSON.stringify(entries));
      };
      return tidy(argv, { root, run, env: { XDG_CACHE_HOME: root }, which, configure }).catch(
        (e: unknown) => e,
      );
    };
    rmSync(join(root, 'build/debug'), { recursive: true, force: true });
    const lacking = (await lintNew(['src/new.cpp'], '')) as ScriptExit;
    expect(made).toBe(1); // it is in no build: said, not tried again
    expect(lacking.message).toContain('src/new.cpp is not in build/debug');
    linted.length = 0;
    expect(await lintNew(['src/new.cpp'], at)).toBe(0);
    expect(linted).toContain('src/new.cpp');
    expect(made).toBe(2);
    await lintNew(['src/new.cpp'], at); // there by now
    expect(made).toBe(2);
    await lintNew(['src/gone.cpp'], at); // no such file: nothing a configure would find
    expect(made).toBe(2);
    await lintNew(['--preset', 'asan', 'src/new.cpp'], at); // named: somebody else's
    expect(made).toBe(2);
  });

  test('compileEntries: every command of a file, by its path in the repo', () => {
    const at = join(root, 'src/a.cpp');
    const entries = [
      { directory: root, file: at, command: 'g++ -DONE' },
      { directory: join(root, 'src'), file: 'a.cpp', command: 'g++ -DTWO' },
    ];
    put(at, '');
    put(join(root, 'build/debug/compile_commands.json'), JSON.stringify(entries));
    const db = compileEntries(root, join(root, 'build/debug'));
    expect(db?.get('src/a.cpp')).toEqual(entries);
  });
});
