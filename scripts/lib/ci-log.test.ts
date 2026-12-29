// Recorded CI job logs (scripts/fixtures/ci-failures/, cut from real runs, runner tokens replaced)
// through the extractors and the classifier.

import { describe, expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { CAUSE_CAP, Causes, cleanLine, FailedTests, saysNothing } from './ci-log';

const fixture = (name: string): Causes => {
  const c = new Causes();
  const text = readFileSync(join(import.meta.dir, '../fixtures/ci-failures', name), 'utf8');
  for (const line of text.split('\n')) c.push(line);
  return c;
};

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
  });

  test('a failed Bun test: its name, then what was expected, received and where; once', () => {
    const c = fixture('bun-test.log');
    expect(c.lines()).toEqual([
      '(fail) a resume waits until the lol of before is really gone',
      '  error: expect(received).toContain(expected)',
      '  Expected to contain: "gone"',
      '  Received: ""',
      '  at <anonymous> (web/packages/relay/src/box/sessions.test.ts:152:74)',
      'Process completed with exit code 1.',
    ]);
    expect(c.stage).toContain('bin/check: web gate is red after 94s');
  });

  // Failure first: of #243's red browser test it showed one word, "Switch", the first of the page.
  test('a Bun test that threw: the error by its name, not what the annotation begins with', () => {
    const c = new Causes();
    c.push('UnreachableError: never: in the terminal: there 42');
    c.push('the page:');
    c.push('Switch');
    c.push('##[error]Switch');
    c.push('New task');
    c.push('(fail) e2e · one visit [50898.53ms]');
    expect(c.lines()).toEqual([
      '(fail) e2e · one visit',
      '  UnreachableError: never: in the terminal: there 42',
    ]);
  });

  test('two Bun tests with the same error are two causes; an error outside a test stays one', () => {
    const c = new Causes();
    for (const name of ['one', 'two']) {
      c.push('error: expect(received).toBe(expected)');
      c.push('##[error]Expected: 1');
      c.push(`(fail) ${name} [0.10ms]`);
    }
    c.push('(fail) slow [5000.12ms]');
    c.push('  ^ this test timed out after 5000ms.');
    c.push('error: Cannot find module "x"');
    c.push('##[error]Cannot find module "x"');
    expect(c.lines()).toEqual([
      '(fail) one',
      '  error: expect(received).toBe(expected)',
      '(fail) two',
      '  error: expect(received).toBe(expected)',
      '(fail) slow',
      '  ^ this test timed out after 5000ms.',
      'Cannot find module "x"',
    ]);
  });

  test('a long diff of a Bun test leaves room for the line it failed at', () => {
    const c = new Causes();
    c.push('error: expect(received).toEqual(expected)');
    for (let i = 0; i < 30; i += 1) c.push(`+   "line ${i}",`);
    c.push('      at <anonymous> (/home/runner/work/lol/lol/scripts/a.test.ts:7:3)');
    c.push('(fail) long [1.00ms]');
    const lines = c.lines();
    expect(lines[0]).toBe('(fail) long');
    expect(lines.at(-1)).toBe('  at <anonymous> (scripts/a.test.ts:7:3)');
  });

  test("a stage's digest that quotes an error: line is still its digest", () => {
    const c = new Causes();
    c.push('  error: the lockfile is stale');
    c.push('bin/check: scripts is red after 1s · log tmp/x.log');
    expect(c.lines()).toEqual(['error: the lockfile is stale']);
  });

  test('clang-tidy errors, repo-relative, once', () => {
    const c = fixture('tidy.log');
    expect(c.lines()).toEqual([
      "src/lol/net/http.cpp:88:10: error: the parameter 'body' is copied for each invocation but only used as a const reference [performance-unnecessary-value-param,-warnings-as-errors]",
      'Process completed with exit code 1.',
    ]);
  });

  test('the cap keeps the first lines and says how many it dropped', () => {
    const c = new Causes();
    for (let i = 0; i < 60; i += 1) c.push(`src/a.cpp:${i}:1: error: boom ${i}`);
    const lines = c.lines();
    expect(lines).toHaveLength(CAUSE_CAP);
    expect(lines.at(-1)).toBe('… 21 more cause line(s) in the log');
  });

  test('memory stays bounded past the cap: later causes are counted, not kept', () => {
    const c = new Causes();
    for (let i = 0; i < 50_000; i += 1) c.push(`##[error]annotation ${i}`);
    c.push('tests/x_test.cpp:9: FAILED:');
    expect(c.lines()).toHaveLength(CAUSE_CAP);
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

test('a long diagnostic is read, keyed and shown by its start only', () => {
  const c = new Causes();
  const long = `src/a.cpp:1:1: error: ${'x'.repeat(1 << 20)}`;
  c.push(long);
  c.push(`${long}y`);
  const lines = c.lines();
  expect(lines).toHaveLength(1);
  expect(lines[0]?.length).toBeLessThanOrEqual(240);
});

test('a compiler that crashes on our code is a cause, with its line', () => {
  const c = new Causes();
  const crash =
    'src/lol/tools/git_stop.cpp:460:32: internal compiler error: in gimple_add_tmp_var, at gimplify.cc:834';
  c.push(`../../${crash}`);
  expect(c.lines()).toEqual([crash]);
});

test("a red stage no extractor knows: the lines bin/check's own digest printed above its verdict", () => {
  const c = new Causes();
  const digest = [
    '  check-public-tree: scanned 9 tracked files',
    '  tests/a_test.cpp: secret token',
    '  check-public-tree: RED, DO NOT PUSH: 1 finding(s)',
  ];
  c.push('  an indented line of an earlier step');
  c.push('##[endgroup]');
  for (const line of digest) c.push(`2026-12-23T12:06:42.1234567Z ${line}`);
  c.push('bin/check: public tree is red after 0s · log tmp/x.log');
  c.push('##[error]Process completed with exit code 1.');
  expect(c.lines()).toEqual([
    'check-public-tree: scanned 9 tracked files',
    '  tests/a_test.cpp: secret token',
    '  check-public-tree: RED, DO NOT PUSH: 1 finding(s)',
    'Process completed with exit code 1.',
  ]);
});

test("the log's last lines are kept, at most 15, for a job no extractor recognised", () => {
  const c = new Causes();
  for (let i = 0; i < 40; i += 1) c.push(`npm ERR! line ${i}`);
  expect(c.lines()).toEqual([]);
  expect(c.tail()).toHaveLength(15);
  expect(c.tail().at(-1)).toBe('npm ERR! line 39');
});

test('bin/setup missing a tool: its missing: line and the exit code', () => {
  expect(fixture('setup-missing.log').lines()).toEqual([
    'bin/setup: missing: clang-tidy-19 (sudo apt-get install -y clang-tidy-19)',
    'Process completed with exit code 75.',
  ]);
});

test("a cause no extractor knows: the failed step's own last lines, not the runner's word for it", () => {
  // The musl build over its size budget (run 51830386886): the steps after it save caches.
  const said = [
    '##[group]Run ci/build-musl.sh',
    'env:',
    '##[endgroup]',
    '##[group]a group of the step itself',
    'build-musl: 163 misses',
    '##[endgroup]',
    'build-musl: build/dist-linux/lol is 17969888 bytes, over the 17 MiB budget (bench/budgets.json)',
    '##[error]Process completed with exit code 1.',
    '##[group]Run actions/cache/save@55cc8345',
    'with:',
    '##[endgroup]',
    'Cache saved',
  ];
  const c = new Causes();
  for (const l of said) c.push(`2026-12-25T18:43:28.1Z ${l}`);
  expect(c.lines().every(saysNothing)).toBe(true);
  expect(c.tail()).toEqual([
    'build-musl: 163 misses',
    'build-musl: build/dist-linux/lol is 17969888 bytes, over the 17 MiB budget (bench/budgets.json)',
  ]);
  // A cause that was recognised is shown with the exit code beside it, as before.
  const known = new Causes();
  for (const l of ['src/a.cpp:1:2: error: no', '##[error]Process completed with exit code 1.'])
    known.push(l);
  expect(known.lines()[0]).toBe('src/a.cpp:1:2: error: no');
  expect(known.lines().every(saysNothing)).toBe(false);
});

describe('the names of the failed tests', () => {
  const names = (lines: readonly string[]): string[] => {
    const f = new FailedTests();
    for (const l of lines) f.push(`2026-12-28T03:28:43.1Z ${l}`);
    return f.names();
  };
  const rule = '-'.repeat(79);
  const dots = '.'.repeat(79);
  const block = (...head: string[]): string[] => [
    rule,
    ...head,
    rule,
    'tests/a_test.cpp:1',
    dots,
    '',
  ];

  test("ctest's list, without the e2e prefix; Catch2's own name of the same case is not a second", () => {
    expect(
      names([
        ...block('e2e: a line queued at /exit'),
        'tests/e2e/a.cpp:46: FAILED:',
        'The following tests did not run:',
        '\t 31 - never started (Skipped)',
        '',
        'The following tests FAILED:',
        '\t4388 - e2e/e2e: a line queued at /exit (Failed) e2e',
        '\t4389 - ui: it (hangs) (Timeout)',
        'Errors while running CTest',
        '\t4390 - not of the list (Failed)',
      ]),
    ).toEqual(['e2e: a line queued at /exit', 'ui: it (hangs)']);
  });

  test('a shard has no list: the name above each FAILED, a long one whole, sections left out', () => {
    expect(
      names([
        ...block('a: green, only warns'),
        'tests/a_test.cpp:3: warning:',
        '',
        ...block(
          'mcp stdio: a cancelled call sends notifications/cancelled and reports',
          '           cancelled',
          '  over a pipe',
          '    twice',
        ),
        'tests/a_test.cpp:9: FAILED:',
        '  CHECK( r.is_error )',
        '',
        'tests/a_test.cpp:10: FAILED:',
        ...block(
          'a name without a colon that is longer than the line is wide goes on in the',
          'next one',
        ),
        'tests/a_test.cpp:12: FAILED:',
      ]),
    ).toEqual([
      'mcp stdio: a cancelled call sends notifications/cancelled and reports cancelled',
      'a name without a colon that is longer than the line is wide goes on in the next one',
    ]);
  });

  test('two names that differ in a space alone are two tests; a name broken inside a word is whole', () => {
    expect(
      names([
        'The following tests FAILED:',
        '\t 7 - parse AB (Failed) parse',
        '\t 8 - parse A B (Failed) parse',
      ]),
    ).toEqual(['parse AB', 'parse A B']);
    expect(
      names([
        ...block(
          'stream: a 400 asking for what the history needs turns its quirk on for the re-',
          '        send',
        ),
        'tests/a_test.cpp:9: FAILED:',
        ...block(
          'a run that was cut in the middle of a step goes on with what it had done so far -',
          'or says why',
        ),
        'tests/a_test.cpp:9: FAILED:',
      ]),
    ).toEqual([
      'stream: a 400 asking for what the history needs turns its quirk on for the re-send',
      'a run that was cut in the middle of a step goes on with what it had done so far - or says why',
    ]);
  });

  test("Bun's, and none where a build broke", () => {
    expect(
      names(['(pass) one [2ms]', '(fail) web > two [1.20ms]', '(fail) web > two [2ms]']),
    ).toEqual(['web > two']);
    expect(names(['src/a.cpp:1:2: error: no', rule, 'a.cpp:1: FAILED:'])).toEqual([]);
  });

  test('from a recorded shard', () => {
    const f = new FailedTests();
    const log = join(import.meta.dir, '../fixtures/ci-failures/catch2.log');
    for (const l of readFileSync(log, 'utf8').split('\n')) f.push(l);
    expect(f.names()).toEqual(['a write cancelled while it waits for a path lock writes nothing']);
  });
});
