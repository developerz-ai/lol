import { describe, expect, test } from 'bun:test';
import {
  impactTests,
  isUnitTest,
  lastJson,
  needsBrowser,
  needsDatabase,
  parseEnvFile,
  parseWebPart,
  verdictLines,
  verifyArgs,
  workspaceOf,
} from './web';

describe('LOL_WEB_PART', () => {
  test('what names no part is refused, never read as the whole gate', () => {
    for (const bad of [
      '',
      'unit ',
      'unit,',
      'unit 0/2',
      'unit 3/2',
      'unit 1',
      '--json',
      'a b',
      'unit 1/2 x',
    ])
      expect({ bad, part: parseWebPart(bad) }).toEqual({ bad, part: undefined });
  });

  test("a part is x verify's --only and --shard", () => {
    expect(verifyArgs(parseWebPart('unit,contract-diff 1/2'))).toEqual([
      '--only',
      'unit,contract-diff',
      '--shard',
      '1/2',
    ]);
    expect(verifyArgs(parseWebPart('live'))).toEqual(['--only', 'live']);
    expect(verifyArgs(undefined)).toEqual([]);
  });

  test('the whole gate needs a database and a browser, the static part neither', () => {
    const needs = (text: string | undefined): boolean[] => {
      const part = text === undefined ? undefined : parseWebPart(text);
      return [needsDatabase(part), needsBrowser(part)];
    };
    expect(needs(undefined)).toEqual([true, true]);
    expect(needs('typecheck,e2e')).toEqual([true, true]);
    expect(needs('unit,contract,job')).toEqual([true, false]);
    expect(needs('lint,budgets')).toEqual([false, false]);
  });
});

test('an env file: comments and what is no name are left out', () => {
  const text = '# TEST_X=no\nTEST_DATABASE_URL=postgres://u:p@h/d?a=b\n bad=1\nEMPTY=\n';
  expect(parseEnvFile(text)).toEqual({ TEST_DATABASE_URL: 'postgres://u:p@h/d?a=b', EMPTY: '' });
});

test('unit tests are the ones that need no server and no browser', () => {
  expect(['a.test.ts', 'b/c.island.test.tsx'].every(isUnitTest)).toBe(true);
  expect(['a.live.test.ts', 'a.e2e.test.ts', 'a.ts', 'test.ts'].some(isUnitTest)).toBe(false);
});

test('a workspace is an app or a package', () => {
  expect(workspaceOf('packages/relay/src/box/a.ts')).toBe('packages/relay');
  expect(workspaceOf('apps/web/server.ts')).toBe('apps/web');
  expect(workspaceOf('docker/Dockerfile')).toBeUndefined();
});

describe('x impact', () => {
  test('a refusal is no answer, not "no test"', () => {
    expect(impactTests('{"ok":false,"command":"impact","findings":[]}')).toBeUndefined();
    expect(impactTests('')).toBeUndefined();
    expect(impactTests('{"ok":true,"data":{}}')).toBeUndefined();
  });
  test('the names of the tests', () => {
    const doc = { ok: true, data: { tests: [{ id: 'test:a.test.ts', name: 'a.test.ts' }, {}] } };
    expect(impactTests(`$ x impact\n${JSON.stringify(doc)}\n`)).toEqual(['a.test.ts']);
  });
});

describe('the verdict for a reader', () => {
  const step = (name: string, ok: boolean, more: object = {}) => ({
    name,
    ok,
    durationMs: 1540,
    findings: [],
    ...more,
  });
  const doc = (ok: boolean, steps: object[], more: object = {}) =>
    lastJson(
      `progress\n${JSON.stringify({ ok, command: 'verify', summary: 's', steps, ...more })}\n`,
    );

  test('what is no x verify document is none: the caller calls that red', () => {
    expect(verdictLines(undefined)).toBeUndefined();
    expect(verdictLines(lastJson('{"ok":true,"command":"build"}'))).toBeUndefined();
    expect(verdictLines(lastJson('{"ok":true,"steps":'))).toBeUndefined();
    expect(lastJson('[1]')).toBeUndefined();
  });

  test('red: the output of the red steps, then each finding as one error line, then which', () => {
    const findings = [
      { code: 'X_A', cause: 'two\n  lines', fix: 'bunx x y', at: 'apps/web/a.ts:3' },
      { code: 'X_B', cause: 'no place', fix: 'z' },
    ];
    const red = doc(false, [
      step('lint', true),
      step('unit', false, { findings, output: `${'x\n'.repeat(60)}(fail) a > b\n` }),
    ]);
    const lines = verdictLines(red) ?? [];
    expect(lines[0]).toBe('--- web unit');
    expect(lines.filter((l) => l === 'x')).toHaveLength(39);
    expect(lines.slice(-4)).toEqual([
      '(fail) a > b',
      'web unit: error: apps/web/a.ts:3: X_A: two lines · fix: bunx x y',
      'web unit: error: X_B: no place · fix: z',
      'web: error: red: unit',
    ]);
  });

  test('a failing test far above the end is shown with what bun says of it, the green ones are not', () => {
    const output = [
      '##[group]a.test.ts:',
      '(pass) first [1.00ms]',
      '10 |   expect(listed()).toBeDefined();',
      'error: expect(received).toBeDefined()',
      '(fail) second [97.12ms]',
      ...Array.from({ length: 60 }, (_, at) => `(pass) ${at}`),
      '##[endgroup]',
      '1 tests failed:',
      '(fail) second [97.12ms]',
    ].join('\n');
    const lines = verdictLines(doc(false, [step('unit', false, { output })])) ?? [];
    expect(lines.slice(0, 5)).toEqual([
      '--- web unit',
      '10 |   expect(listed()).toBeDefined();',
      'error: expect(received).toBeDefined()',
      '(fail) second [97.12ms]',
      '(pass) 23',
    ]);
    expect(lines.slice(-3)).toEqual([
      '1 tests failed:',
      '(fail) second [97.12ms]',
      'web: error: red: unit',
    ]);
  });

  test('however long its diff is, the message of a failing test stays, and so does its end', () => {
    const output = [
      ...Array.from({ length: 50 }, (_, at) => `${at} | source`),
      'TypeError: no such thing',
      ...Array.from({ length: 300 }, (_, at) => `+ diff ${at}`),
      '      at a.test.ts:3',
      '(fail) long',
      ...Array.from({ length: 60 }, (_, at) => `(pass) ${at}`),
    ].join('\n');
    const lines = verdictLines(doc(false, [step('unit', false, { output })])) ?? [];
    expect(lines.slice(1, 11)).toEqual([
      ...Array.from({ length: 8 }, (_, at) => `${at + 42} | source`),
      'TypeError: no such thing',
      '+ diff 0',
    ]);
    const end = lines.indexOf('(fail) long');
    expect(lines.slice(end - 2, end)).toEqual(['+ diff 299', '      at a.test.ts:3']);
    expect(end).toBeLessThan(60);
  });

  test('a line that a test logs and that looks like a message does not take the place of it', () => {
    const filler = (what: string) => Array.from({ length: 60 }, (_, at) => `${what} ${at}`);
    const said = ['error: retrying', ...filler('log'), 'error: expect(received).toBe(expected)'];
    const output = [...said, ...filler('+ diff'), '(fail) it', ...filler('(pass)')].join('\n');
    const lines = verdictLines(doc(false, [step('unit', false, { output })])) ?? [];
    for (const line of ['error: retrying', 'error: expect(received).toBe(expected)', '+ diff 59'])
      expect(lines).toContain(line);
    expect(lines).not.toContain('log 40');
    expect(lines).not.toContain('+ diff 35');
  });

  test('a hundred failing tests do not fill the log: five with their message, all in the end', () => {
    const output = Array.from({ length: 100 }, (_, at) => `error: ${at}\n(fail) ${at}`).join('\n');
    const lines = verdictLines(doc(false, [step('unit', false, { output })])) ?? [];
    expect(lines.filter((line) => line.startsWith('(fail) '))).toHaveLength(5 + 20);
  });

  test('a refusal without a red step is red and says why', () => {
    const own = doc(false, [], { findings: [{ code: 'X_CLI_BAD_FLAG', cause: 'c', fix: 'f' }] });
    expect(verdictLines(own)).toEqual([
      'web gate: error: X_CLI_BAD_FLAG: c · fix: f',
      'web: error: red: s',
    ]);
  });

  test('green: one line with each step and its time', () => {
    const green = doc(true, [step('unit', true), step('job', true, { skipped: true })]);
    expect(verdictLines(green)).toEqual(['web: green: unit 1.5s, job skipped']);
  });
});
