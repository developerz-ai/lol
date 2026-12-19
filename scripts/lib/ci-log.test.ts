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

const failed: JobFacts = { conclusion: 'failure', steps: 20, failedSteps: 1 };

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

  test('Catch2: the FAILED line, its assertion and the expansion', () => {
    const c = fixture('catch2.log');
    expect(c.lines().slice(0, 9)).toEqual([
      'tests/tools_mmap_test.cpp:428: FAILED:',
      '  CHECK( r.is_error )',
      '  false',
      'tests/tools_mmap_test.cpp:429: FAILED:',
      '  CHECK( r.content.find("cancelled") != std::string::npos )',
      '  18446744073709551615 (0xffffffffffffffff)',
      'tests/tools_mmap_test.cpp:430: FAILED:',
      '  CHECK( slurp(h.dir, "a.txt") == "alpha\\n" )',
      '  "overwritten',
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
    expect(lines.at(-1)).toBe('… 21 more line(s) in the log');
  });
});

describe('classify', () => {
  test('bin/setup missing a tool, exit 75: setup', () => {
    const c = fixture('setup-missing.log');
    expect(c.lines()).toEqual([
      'bin/setup: missing: clang-tidy-19 (sudo apt-get install -y clang-tidy-19)',
      'Process completed with exit code 75.',
    ]);
    expect(classify(failed, c).class).toBe('setup');
  });

  test('a clone of vcpkg timing out: infra', () => {
    const c = fixture('setup-network.log');
    expect(classify(failed, c)).toEqual({
      class: 'infra',
      why: "fatal: unable to access 'https://github.com/microsoft/vcpkg/': SSL connection timeout",
    });
  });

  test('vcpkg failing to read its baseline: infra', () => {
    const c = new Causes();
    c.push('error: failed to git show versions/baseline.json in the vcpkg repository');
    c.push('##[error]Process completed with exit code 1.');
    expect(classify(failed, c).class).toBe('infra');
  });

  test('cancelled without a failing step: infra; the runner lost: infra', () => {
    expect(
      classify({ conclusion: 'cancelled', steps: 20, failedSteps: 0 }, fixture('cancelled.log')),
    ).toEqual({ class: 'infra', why: 'cancelled without a failing step' });
    expect(
      classify({ conclusion: 'cancelled', steps: 20, failedSteps: 0 }, fixture('runner-lost.log'))
        .why,
    ).toContain('runner has received a shutdown signal');
    expect(classify({ conclusion: 'failure', steps: 0, failedSteps: 0 }, new Causes()).class).toBe(
      'infra',
    );
  });

  test('a network error inside a failing test is still code', () => {
    const c = new Causes();
    c.push('tests/net_test.cpp:10: FAILED:');
    c.push('  CHECK( r.has_value() )');
    c.push('with expansion:');
    c.push('  false');
    c.push('Could not resolve host: example.invalid');
    expect(classify(failed, c).class).toBe('code');
  });
});
