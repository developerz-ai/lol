import { expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { legNamed, listLines, planFor, webPlanFor } from './ci';
import { ciScope } from './lib/ci-scope';
import type { Leg } from './lib/workflow';

const leg = (name: string, args: string, shard = '1/1', nightly = false): Leg => ({
  name,
  cc: 'clang-19',
  cxx: 'clang++-19',
  args: args.split(' '),
  shard,
  part: '1/1',
  nightly,
});
const legs = [
  leg('gcc-14', '--only asan'),
  leg('gcc-14-e2e', '--only e2e', '1/1', true),
  leg('bench', '--only bench'),
  leg('tidy-1', '--only tidy', '1/2'),
  leg('tidy-2', '--only tidy', '2/2'),
];

test('bin/ci --list marks the legs CI runs for this change, and why', () => {
  const scope = ciScope(legs, {
    event: 'local',
    changed: ['tests/net_test.cpp'],
    deleted: [],
    sources: new Map([['tests/net_test.cpp', '\n']]),
    gate: new Set(),
  });
  const web = [{ name: 'web-unit', part: 'unit,job' }];
  expect(listLines(scope, web)).toEqual([
    'gcc-14           runs   tests/net_test.cpp can break it',
    'gcc-14-e2e       skips  the nightly and a run by hand only',
    'bench            skips  only tests changed (tests/net_test.cpp)',
    'tidy-1           runs   shard 1/1: 1 file(s) to lint in 1 leg(s)',
    'tidy-2           skips  1 file(s) need 1 leg(s)',
    'web-unit         skips  nothing web/ reads changed: unit,job',
    'lint             job    a CI job of its own',
    'revert-guard     job    a CI job of its own',
    'fuzz             job    a CI job of its own',
    'macos            job    a CI job of its own',
    'release-bench    job    release.yml',
    'release-budgets  job    release.yml',
    'scope: tests/net_test.cpp: tests only, no bench; tidy: 1 file(s), 1 leg(s)',
  ]);
});

test('bin/ci hands bin/check the part of the tests its leg builds', () => {
  const half = { ...leg('gcc-14-2', '--only asan'), part: '2/2' };
  expect(planFor(half).env).toMatchObject({ LOL_TIDY_SHARD: '1/1', LOL_TEST_PART: '2/2' });
});

// CI spreads a stage over machines; here is one, and bin/check's own note says `bin/ci gcc-14`.
test('a name without its number is the whole of it: gcc-14 for gcc-14-1 and -2, tidy for tidy-k', () => {
  const split = [
    { ...leg('gcc-14-1', '--only asan'), part: '1/2' },
    { ...leg('gcc-14-2', '--only asan'), part: '2/2' },
    ...legs.slice(1),
  ];
  expect(legNamed(split, 'gcc-14')).toEqual({ ...leg('gcc-14', '--only asan'), part: '1/1' });
  expect(legNamed(split, 'tidy')).toEqual(leg('tidy', '--only tidy', '1/1'));
  expect(legNamed(split, 'gcc-14-2')?.part).toBe('2/2');
  expect(legNamed(split, 'gcc-14-e2e')?.nightly).toBe(true);
  for (const none of ['gcc', 'gcc-14-3', 'bench-1', ''])
    expect(legNamed(split, none)).toBeUndefined();
});

test('a kill of bin/ci ends the leg it runs, and does not wait for it', async () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol-ci-kill-'));
  const [script, pid] = [join(dir, 'leg.ts'), join(dir, 'pid')];
  const leg = ['sh', '-c', 'echo $$ > "$0"; exec sleep 60', pid];
  writeFileSync(
    script,
    `import { passThrough } from '${join(import.meta.dir, 'ci.ts')}';
import { main } from '${join(import.meta.dir, 'lib/exit.ts')}';
await main(() => passThrough('leg', ${JSON.stringify(leg)}, '/'));
`,
  );
  const child = Bun.spawn(['bun', script], { stderr: 'ignore' });
  let running = 0;
  try {
    while (!existsSync(pid) || readFileSync(pid, 'utf8') === '') await Bun.sleep(5);
    running = Number(readFileSync(pid, 'utf8'));
    child.kill('SIGTERM');
    expect(await Promise.race([child.exited, Bun.sleep(4000).then(() => 'waits')])).toBe(130);
    expect(() => process.kill(running, 0)).toThrow();
    running = 0;
  } finally {
    child.kill('SIGKILL');
    if (running > 0) process.kill(running, 'SIGKILL');
    rmSync(dir, { recursive: true, force: true });
  }
});

test('bin/ci hands bin/check exactly the web leg', () => {
  expect(webPlanFor({ name: 'web-live', part: 'live 1/2' })).toEqual({
    argv: ['bin/check', '--only', 'web'],
    env: { LOL_WEB_PART: 'live 1/2' },
  });
});
