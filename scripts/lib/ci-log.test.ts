// Recorded CI job logs (scripts/fixtures/ci-failures/, cut from real runs, runner tokens replaced)
// through the extractors and the classifier.

import { describe, expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { CAUSE_CAP, Causes, classify, cleanLine, type JobFacts } from './ci-log';

const fixture = (name: string): Causes => {
  const c = new Causes();
  const text = readFileSync(join(import.meta.dir, '../fixtures/ci-failures', name), 'utf8');
  for (const line of text.split('\n')) c.push(line);
  return c;
};

const failed: JobFacts = {
  conclusion: 'failure',
  steps: 20,
  failedSteps: 1,
  failedStep: 'Run bin/check --only asan',
};
const cancelled: JobFacts = { conclusion: 'cancelled', steps: 20, failedSteps: 0, failedStep: '' };
const setupStep = (name: string): JobFacts => ({ ...failed, failedStep: name });

test('a raw line loses its BOM, timestamp and colour', () => {
  expect(cleanLine('\uFEFF2026-12-18T22:40:17.6405521Z \x1b[36;1mbin/setup\x1b[0m\r')).toBe(
    'bin/setup',
  );
});

describe('extractors', () => {
  test('compiler errors: file:line: message, once each, from the build and the digest', () => {
    const c = fixture('asan-build.log');
    expect(c.lines()).toEqual([
      'tests/store_sessions_test.cpp:614:61: error: possibly dangling reference to a temporary [-Werror=dangling-reference]',
      'tests/store_sessions_test.cpp:642:61: error: possibly dangling reference to a temporary [-Werror=dangling-reference]',
      'Process completed with exit code 1.',
    ]);
    expect(c.stage).toMatch(/^bin\/check: asan build is red after 50s · log tmp\/lol\/check\//);
    expect(classify(failed, c).class).toBe('code');
  });

  test('Catch2: the FAILED line, its assertion and the whole expansion, both operands', () => {
    const c = fixture('catch2.log');
    expect(c.lines()).toEqual([
      'tests/tools_mmap_test.cpp:428: FAILED:',
      '  CHECK( r.is_error )',
      '  false',
      'tests/tools_mmap_test.cpp:429: FAILED:',
      '  CHECK( r.content.find("cancelled") != std::string::npos )',
      '  18446744073709551615 (0xffffffffffffffff)',
      '  !=',
      '  18446744073709551615 (0xffffffffffffffff)',
      'tests/tools_mmap_test.cpp:430: FAILED:',
      '  CHECK( slurp(h.dir, "a.txt") == "alpha\\n" )',
      '  "overwritten',
      '  "',
      '  ==',
      '  "alpha',
      '  "',
      'Process completed with exit code 1.',
    ]);
    expect(c.stage).toContain('bin/check: asan unit tests is red after 67s');
    expect(classify(failed, c).class).toBe('code');
  });

  test('a sanitizer report: its line, three lol frames, SUMMARY; and the ctest failed list', () => {
    const c = fixture('tsan.log');
    const lines = c.lines();
    const at = lines.indexOf('WARNING: ThreadSanitizer: data race (pid=7302)');
    expect(at).toBeGreaterThan(-1);
    expect(lines.slice(at + 1, at + 5)).toEqual([
      '  #0 <null> <null> (lol+0x5863d4) (BuildId:',
      '  #1 <null> <null> (lol+0x14621db) (BuildId:',
      '  #2 <null> <null> (lol+0xdc9a95) (BuildId:',
      '  SUMMARY: ThreadSanitizer: data race (build/tsan/',
    ]);
    const ctest = lines.indexOf('The following tests FAILED:');
    expect(lines[ctest + 1]).toBe(
      '  1896 - e2e/e2e: -m <name> finds a newly shipped model while another provider is down (Failed) e2e',
    );
    // bin/check's own digest repeats the heads: each is shown once.
    expect(lines.filter((l) => l.includes('model_test.cpp:313: FAILED:'))).toHaveLength(1);
    expect(
      lines.filter((l) => l === 'WARNING: ThreadSanitizer: data race (pid=7302)'),
    ).toHaveLength(1);
    expect(classify(failed, c).class).toBe('code');
  });

  test('clang-tidy errors, repo-relative, once', () => {
    const c = fixture('tidy.log');
    expect(c.lines()).toEqual([
      "src/lol/net/http.cpp:88:10: error: the parameter 'body' is copied for each invocation but only used as a const reference [performance-unnecessary-value-param,-warnings-as-errors]",
      'Process completed with exit code 1.',
    ]);
    expect(classify(failed, c).class).toBe('code');
  });

  test('the cap keeps the first lines and says how many it dropped', () => {
    const c = new Causes();
    for (let i = 0; i < 60; i += 1) c.push(`src/a.cpp:${i}:1: error: boom ${i}`);
    const lines = c.lines();
    expect(lines).toHaveLength(CAUSE_CAP);
    expect(lines.at(-1)).toBe('… 21 more cause line(s) in the log');
  });

  test('memory stays bounded past the cap, and a failure past it still counts as code', () => {
    const c = new Causes();
    for (let i = 0; i < 50_000; i += 1) c.push(`##[error]annotation ${i}`);
    expect(c.evidence).toBe(false);
    c.push('tests/x_test.cpp:9: FAILED:');
    expect(c.lines()).toHaveLength(CAUSE_CAP);
    expect(c.evidence).toBe(true);
    expect(classify(cancelled, c).class).toBe('code');
  });

  test('a UBSan report without SUMMARY ends at the stage line, which is still read', () => {
    const c = new Causes();
    c.push('src/lol/net/sse.cpp:41:12: runtime error: signed integer overflow');
    c.push('    #0 0x5 in lol::sse::parse src/lol/net/sse.cpp:41');
    c.push('bin/check: asan unit tests is red after 9s · log tmp/x.log');
    c.push('##[error]Process completed with exit code 1.');
    expect(c.stage).toBe('bin/check: asan unit tests is red after 9s · log tmp/x.log');
    expect(c.lines()).toEqual([
      'src/lol/net/sse.cpp:41:12: runtime error: signed integer overflow',
      '  #0 0x5 in lol::sse::parse src/lol/net/sse.cpp:41',
      'Process completed with exit code 1.',
    ]);
  });

  test('escape sequences (OSC too) and control characters never reach the terminal', () => {
    const osc =
      '\x1b]52;c;cHduZWQ=\x07\x1b]8;;https://example.invalid\x1b\\src/a.cpp:1:1: error: x\x1b[2K\x07\x9b2J';
    expect(cleanLine(osc)).toBe('src/a.cpp:1:1: error: x\\x07');
    expect(cleanLine('a\x00b\x7fc\x85d\te')).toBe('a\\x00b\\x7fc\\x85d\te');
  });
});

describe('classify', () => {
  test('bin/setup missing a tool, exit 75: setup, with its evidence lines', () => {
    const c = fixture('setup-missing.log');
    expect(c.lines()).toEqual([
      'bin/setup: missing: clang-tidy-19 (sudo apt-get install -y clang-tidy-19)',
      'Process completed with exit code 75.',
    ]);
    expect(classify(setupStep('Run bin/setup'), c).class).toBe('setup');
  });

  test('a setup step failing (bin/setup cloning vcpkg times out): infra, from the step name', () => {
    const c = fixture('setup-network.log');
    expect(classify(setupStep('Run bin/setup'), c)).toEqual({
      class: 'infra',
      why: 'the setup step "Run bin/setup" failed',
    });
    for (const name of ['Restore vcpkg packages', 'Run actions/checkout@3d3c42e5', 'Install tools'])
      expect(classify(setupStep(name), new Causes()).class).toBe('infra');
  });

  test('the same network error in a build or test step is code', () => {
    const c = fixture('setup-network.log');
    expect(classify(failed, c).class).toBe('code');
  });

  test('a mistyped host in a build step is code', () => {
    const c = new Causes();
    c.push(
      "fatal: unable to access 'https://githb.com/acme/dep.git/': Could not resolve host: githb.com",
    );
    c.push('bin/check: asan configure is red after 3s · log tmp/x.log');
    c.push('##[error]Process completed with exit code 1.');
    expect(classify(failed, c).class).toBe('code');
  });

  test('a recovered 503 in a passing step, then a build failure: code', () => {
    const c = new Causes();
    c.push('npm WARN retry: HTTP 503 Service Unavailable, retrying');
    c.push('added 120 packages in 9s');
    c.push('npm ERR! Missing script: "build"');
    c.push('##[error]Process completed with exit code 1.');
    expect(classify({ ...failed, failedStep: 'Run npm run build' }, c).class).toBe('code');
  });

  test('no failed step and no failure in the log (cancelled, the runner lost): infra', () => {
    expect(classify(cancelled, fixture('cancelled.log')).class).toBe('infra');
    expect(
      classify({ ...cancelled, conclusion: 'failure' }, fixture('runner-lost.log')).class,
    ).toBe('infra');
    expect(
      classify({ ...failed, steps: 0, failedSteps: 0, failedStep: '' }, new Causes()).class,
    ).toBe('infra');
  });

  test('cancelled after a compile error or a failed assertion is code', () => {
    for (const line of ['src/a.cpp:3:4: error: boom', 'tests/a_test.cpp:9: FAILED:']) {
      const c = new Causes();
      c.push(line);
      c.push('##[error]The operation was canceled.');
      expect(classify(cancelled, c).class).toBe('code');
    }
  });

  test('a failed setup step with a failure in the log is code', () => {
    const c = new Causes();
    c.push('src/a.cpp:3:4: error: boom');
    expect(classify(setupStep('Save ccache'), c).class).toBe('code');
  });
});

test('a long diagnostic is read, keyed and shown by its start only', () => {
  const c = new Causes();
  const long = `src/a.cpp:1:1: error: ${'x'.repeat(1 << 20)}`;
  c.push(long);
  c.push(`${long}y`);
  const lines = c.lines();
  expect(lines).toHaveLength(1);
  expect(lines[0]?.length).toBeLessThanOrEqual(240);
});
