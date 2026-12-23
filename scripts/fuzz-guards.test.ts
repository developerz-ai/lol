import { describe, expect, test } from 'bun:test';
import { added, dockerArgs, fuzzOptions, shares } from './fuzz-guards';
import type { ScriptExit } from './lib/exit';
import { commandOf, fuzz, numbers } from './lib/guard-fuzz';

const code = (...argv: string[]): number | undefined => {
  try {
    fuzzOptions(argv);
  } catch (error) {
    return (error as ScriptExit).code;
  }
  return undefined;
};

test('options: whole numbers in range, else exit 64', () => {
  expect(fuzzOptions([])).toEqual({ commands: 20000, seed: 1 });
  expect(fuzzOptions(['--commands', '50', '--seed', '7'])).toEqual({ commands: 50, seed: 7 });
  expect(fuzzOptions(['-h'])).toBeUndefined();
  for (const bad of [['--commands', '0'], ['--seed', 'x'], ['--count', '3'], ['5']])
    expect(code(...bad)).toBe(64);
});

describe('the commands', () => {
  const some = (seed: number): string[] => {
    const next = numbers(seed);
    return Array.from({ length: 3000 }, () => commandOf(next));
  };

  test('a seed gives the same ones again, another seed others', () => {
    expect(some(1)).toEqual(some(1));
    expect(some(1)).not.toEqual(some(2));
  });

  test('every kind of loss the guard knows is among them, and no word is left out', () => {
    const all = some(1);
    for (const kind of [/^rm /, /-delete/, /-exec /, /\| xargs/, /^for /, /^git clean/, /^cd /])
      expect(all.some((command) => kind.test(command))).toBe(true);
    expect(all.filter((command) => /undefined|\bW$/.test(command))).toEqual([]);
  });
});

test('outside its container it runs nothing', async () => {
  const error = await fuzz('/bin/false', '/nowhere', 1, 1, false).catch((e: unknown) => e);
  expect(String(error)).toContain('only in its container');
});

test('the container has no network and sees the machine read-only', () => {
  const args = dockerArgs({
    bun: '/b/bun',
    script: '/r/scripts',
    probe: '/r/probe',
    work: shares(20, 5, 3),
  });
  expect(args).toContain('--network=none');
  const mounts = args.filter((arg) => arg.startsWith('-v='));
  expect(mounts.length).toBe(4);
  expect(mounts.every((mount) => mount.endsWith(':ro'))).toBe(true);
  expect(args.at(-1)).toMatch(/probe 5 7 & \S.*probe 6 7 & \S.*probe 7 6 & wait$/);
});

test('the commands are shared out to the last one, and no worker is there for none', () => {
  expect(shares(1, 4, 8)).toEqual([[4, 1]]);
  expect(shares(10, 1, 4).map(([, count]) => count)).toEqual([3, 3, 2, 2]);
});

test('the workers add up; one that did not finish is no result', () => {
  const loss = { seed: 1, nth: 9, command: 'rm x', gone: ['x'] };
  const one = JSON.stringify({ ran: 2, refused: 3, needless: 1, lost: 40, losses: [loss] });
  expect(added(`${one}\nnoise\n${one}\n`, 2)).toEqual({
    ran: 4,
    refused: 6,
    needless: 2,
    lost: 80, // all of them are counted, the first are shown
    losses: [loss, loss],
  });
  expect(added(one, 2)).toBeUndefined();
});
