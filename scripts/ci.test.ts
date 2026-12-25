import { expect, test } from 'bun:test';
import { listLines, webPlanFor } from './ci';
import { ciScope } from './lib/ci-scope';
import type { Leg } from './lib/workflow';

const leg = (name: string, args: string, shard = '1/1', nightly = false): Leg => ({
  name,
  cc: 'clang-19',
  cxx: 'clang++-19',
  args: args.split(' '),
  shard,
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

test('bin/ci hands bin/check exactly the web leg', () => {
  expect(webPlanFor({ name: 'web-live', part: 'live 1/2' })).toEqual({
    argv: ['bin/check', '--only', 'web'],
    env: { LOL_WEB_PART: 'live 1/2' },
  });
});
