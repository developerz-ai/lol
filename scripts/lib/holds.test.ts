import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { BUILD_LOCK, build } from './cmake';
import { fakeRunner } from './fake-runner';
import { heavyWrap } from './heavy';
import { Holds } from './holds';
import { holderOf, tryLock } from './lock';
import { Steps } from './log';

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

test('the build gets the locks of the build dirs, a step that only reads them does not', async () => {
  const fds: Record<string, number | undefined> = {};
  const fake = fakeRunner(() => ({}));
  const steps = new Steps({
    script: 'bin/t',
    root,
    env: {},
    write: () => undefined,
    run: (argv, options) => {
      fds[argv.includes('cmake') ? 'build' : 'tests'] = options?.fds?.length;
      return fake.run(argv, options);
    },
  });
  const env = { ULTIMATE_HEAVY_HOLD: '/slot' };
  using holds = new Holds({ script: 'bin/t', root, run: fake.run, steps, env });
  await holds.build('tsan', 'asan');
  await build(steps, root, 'asan');
  await steps.step('tests', ['ctest']);
  expect(fds).toEqual({ build: 2, tests: undefined });
});
