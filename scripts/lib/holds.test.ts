import { afterEach, beforeEach, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { BUILD_LOCK } from './cmake';
import { run } from './exec';
import { fakeRunner } from './fake-runner';
import { heavyWrap } from './heavy';
import { Holds } from './holds';
import { holderOf, tryLock } from './lock';
import { Steps } from './log';
import { runTmp } from './run-tmp';

let root: string;
beforeEach(() => {
  root = mkdtempSync(join(tmpdir(), 'lol-holds-'));
});
afterEach(() => rmSync(root, { recursive: true, force: true }));

const lockOf = (preset: string): string => join(root, 'build', preset, BUILD_LOCK);
const free = (preset: string): boolean => {
  using lock = tryLock(lockOf(preset));
  return lock !== undefined;
};

test('every build dir first, then one slot of the queue; all given back at the end', async () => {
  // The queue: open once `gate` exists.
  const gate = join(root, 'gate');
  const heavy = join(root, 'heavy');
  const wait = `while [ ! -e '${gate}' ]; do sleep 0.01; done`;
  const script = `#!/bin/sh\nshift 2\n${wait}\nULTIMATE_HEAVY_HOLD=/slot "$@"\n`;
  writeFileSync(heavy, script, { mode: 0o755 });
  const which = (): string => heavy;
  const env: Record<string, string | undefined> = {};
  const { run } = fakeRunner(() => ({}));
  const said: string[] = [];
  const steps = new Steps({ script: 'bin/t', root, run, env, write: (t) => said.push(t) });
  {
    using holds = new Holds({
      script: 'bin/t',
      root,
      run,
      steps,
      env,
      wait: { which },
      queue: { heavy, which, sayAfterMs: 1 },
    });
    const ready = holds.build('tsan', 'asan');
    while (said.length === 0) await Bun.sleep(1);
    expect(said[0]).toStartWith('  waiting for a heavy slot (tmp/lol/t/');
    // Still in the queue: both dirs are ours, and whoever holds a slot must not wait for them.
    expect([free('asan'), free('tsan')]).toEqual([false, false]);
    expect(JSON.parse(holderOf(lockOf('asan')))).toMatchObject({ script: 'bin/t', queues: true });
    writeFileSync(gate, '');
    await ready;
    expect(JSON.parse(holderOf(lockOf('tsan')))).toMatchObject({ queues: false });
    expect(heavyWrap(['ninja'], env, which)).toEqual(['ninja']); // no step queues again
  }
  expect([free('asan'), free('tsan')]).toEqual([true, true]);
  expect(env['ULTIMATE_HEAVY_HOLD']).toBeUndefined();
});

test('every step keeps the locks of the run: its build dirs, then its TMPDIR', async () => {
  const fds: Record<string, number | undefined> = {};
  const fake = fakeRunner(() => ({}));
  const steps = new Steps({
    script: 'bin/t',
    root,
    env: {},
    write: () => undefined,
    run: (argv, options) => {
      fds[argv.at(-1) ?? ''] = options?.fds?.length;
      return fake.run(argv, options);
    },
  });
  const env = { ULTIMATE_HEAVY_HOLD: '/slot' };
  using holds = new Holds({
    script: 'bin/t',
    root,
    run: fake.run,
    steps,
    env,
    tmp: { disk: root },
  });
  await steps.step('lint', ['lint']);
  await holds.build('tsan', 'asan');
  await steps.step('build', ['build']);
  await steps.step('tests', ['tests'], { env: await holds.testEnv() });
  expect(fds).toEqual({ lint: 0, build: 2, tests: 3 });
});

test('the TMPDIR of a killed run stays as long as its tests run', async () => {
  const tmp = { tmpfs: join(root, 'none'), disk: root, needMib: 0 };
  const said = join(root, 'said');
  const script = join(root, 'check.ts');
  const lib = (name: string): string => join(import.meta.dir, `${name}.ts`);
  const tests = 'echo "$$ $TMPDIR" > "$0.tmp" && mv "$0.tmp" "$0"; exec sleep 60';
  writeFileSync(
    script,
    `import { run } from '${lib('exec')}';
import { Holds } from '${lib('holds')}';
import { Steps } from '${lib('log')}';
const root = ${JSON.stringify(root)};
const steps = new Steps({ script: 'bin/t', root, run, env: {} });
using holds = new Holds({ script: 'bin/t', root, run, steps, env: {}, tmp: ${JSON.stringify(tmp)} });
await steps.step('tests', ['sh', '-c', ${JSON.stringify(tests)}, ${JSON.stringify(said)}], { env: await holds.testEnv() });
`,
  );
  const killed = Bun.spawn(['bun', script], { stderr: 'ignore' });
  while (!existsSync(said)) await Bun.sleep(5);
  const [, pid, path = ''] = /^(\d+) (.*)\n$/.exec(readFileSync(said, 'utf8')) ?? [];
  try {
    killed.kill('SIGKILL');
    await killed.exited;
    using _next = await runTmp(run, tmp);
    expect(existsSync(path)).toBe(true);
  } finally {
    process.kill(Number(pid), 'SIGKILL');
  }
  while (existsSync(path)) {
    using _later = await runTmp(run, tmp);
    await Bun.sleep(5);
  }
});
