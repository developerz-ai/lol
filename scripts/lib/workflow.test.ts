import { expect, test } from 'bun:test';
import { jobIds, parseLegs } from './workflow';

const yaml = `
on: push
jobs:
  changes:
    runs-on: x
  build:
    strategy:
      matrix:
        include:
          - { name: gcc-14, cc: gcc-14, cxx: g++-14, args: "--skip tidy" }
          - { name: tidy-2, cc: clang-19, cxx: clang++-19, args: "--only tidy", shard: 2/4 }
  check:
    steps: []
`;

test('a line that is not a leg is ignored', () => {
  expect(parseLegs('  - { uses: x }\n')).toEqual([]);
});

test('legs with their compiler, args and shard', () => {
  expect(parseLegs(yaml)).toEqual([
    { name: 'gcc-14', cc: 'gcc-14', cxx: 'g++-14', args: ['--skip', 'tidy'], shard: '1/1' },
    { name: 'tidy-2', cc: 'clang-19', cxx: 'clang++-19', args: ['--only', 'tidy'], shard: '2/4' },
  ]);
});

test('job ids', () => {
  expect(jobIds(yaml)).toEqual(['changes', 'build', 'check']);
});
