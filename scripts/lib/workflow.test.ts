import { describe, expect, test } from 'bun:test';
import { jobIds, jobRuns, parseLegs, parseMacosLegs, parseWebLegs } from './workflow';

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
          - { name: late, cc: gcc-14, cxx: g++-14, args: "--only e2e", nightly: true }
          - { name: half-2, cc: gcc-14, cxx: g++-14, args: "--only asan", part: 2/2 }
  check:
    steps: []
`;

test('a line that is not a leg is ignored', () => {
  expect(parseLegs('  - { uses: x }\n')).toEqual([]);
});

test('legs with their compiler, args, shard, part and whether they are nightly', () => {
  const gcc = { cc: 'gcc-14', cxx: 'g++-14' };
  const clang = { cc: 'clang-19', cxx: 'clang++-19' };
  const whole = { shard: '1/1', part: '1/1', nightly: false };
  expect(parseLegs(yaml)).toEqual([
    { name: 'gcc-14', ...gcc, args: ['--skip', 'tidy'], ...whole },
    { name: 'tidy-2', ...clang, args: ['--only', 'tidy'], ...whole, shard: '2/4' },
    { name: 'late', ...gcc, args: ['--only', 'e2e'], ...whole, nightly: true },
    { name: 'half-2', ...gcc, args: ['--only', 'asan'], ...whole, part: '2/2' },
  ]);
});

test("web/'s legs are their own list: none is taken for a compiler's leg, or the other way", () => {
  const web = '        - { name: web-unit, part: "unit,contract 1/2" }\n';
  expect(parseWebLegs(yaml + web)).toEqual([{ name: 'web-unit', part: 'unit,contract 1/2' }]);
  expect(parseLegs(yaml + web)).toEqual(parseLegs(yaml));
});

test("macOS's machines are their own list too", () => {
  const macos = [
    '        - { macos: 1, part: 1/2, args: "" }',
    '        - { macos: e2e, part: e2e, args: "-R ^e2e/", nightly: true }',
    '',
  ].join('\n');
  expect(parseMacosLegs(yaml + macos)).toEqual([
    { name: '1', part: '1/2', args: '', nightly: false },
    { name: 'e2e', part: 'e2e', args: '-R ^e2e/', nightly: true },
  ]);
  expect(parseMacosLegs(yaml)).toEqual([]);
  expect(parseLegs(yaml + macos)).toEqual(parseLegs(yaml));
  expect(parseWebLegs(yaml + macos)).toEqual([]);
});

test('job ids', () => {
  expect(jobIds(yaml)).toEqual(['changes', 'build', 'check']);
});

describe('jobRuns', () => {
  const wf = [
    'jobs:',
    '  a:',
    '    steps:',
    '      - run: bin/x 1',
    '      - name: multi',
    '        run: |',
    '          echo no',
    '  b:',
    '    steps:',
    '      - run: bin/y',
  ].join('\n');
  test("a job's one-line runs, not its neighbour's; none for a missing job", () => {
    expect(jobRuns(wf, 'a')).toEqual(['bin/x 1']);
    expect(jobRuns(wf, 'b')).toEqual(['bin/y']);
    expect(jobRuns(wf, 'c')).toEqual([]);
  });
});
