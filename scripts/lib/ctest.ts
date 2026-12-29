// What ctest is asked to run, so a selection can never be green without testing: bin/test and the
// scoped bin/check build only what they grade, and select by module label.

import { appendFileSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { bareBox } from './bare-box';
import type { Runner } from './exec';
import { EXIT, red, ScriptExit } from './exit';
import { moduleOf } from './includes';
import { ctestResult, type StepOptions, type Steps } from './log';

/**
 * ctest's filter for a run that built only `built` (undefined: everything): each other target
 * registers a `<target>_NOT_BUILT` placeholder that fails.
 */
export const onlyBuilt = (built: readonly string[] | undefined): string[] =>
  built === undefined ? [] : ['-E', '_NOT_BUILT$'];

/** The ctest arguments for `select`: one that matches nothing is red, never "passed". */
export const ctestArgs = (
  select: readonly string[],
  built: readonly string[] | undefined,
): string[] => [...select, ...onlyBuilt(built), '--no-tests=error'];

/**
 * The tests ctest lists with `filters`, as json. `-I` counts only the ones a run's other filters
 * leave, so its numbers come from the list made with exactly those filters, never from another.
 */
export async function listTests(
  run: Runner,
  root: string,
  preset: string,
  script: string,
  filters: readonly string[] = [],
): Promise<string> {
  const shown = await run(['ctest', '--preset', preset, '--show-only=json-v1', ...filters], {
    cwd: root,
  });
  if (shown.code !== 0) throw red(`${script}: ctest --show-only failed: ${shown.stderr.trim()}`);
  return shown.stdout;
}

interface ShownTest {
  readonly name?: string;
  readonly properties?: readonly { readonly name: string; readonly value: unknown }[];
}

const labelsOf = (t: ShownTest): string[] =>
  (t.properties ?? []).flatMap((p) =>
    p.name === 'LABELS' && Array.isArray(p.value) ? p.value.map(String) : [],
  );

/** The labels of `wanted` that no test in `ctest --show-only=json-v1` carries. */
export function untestedLabels(json: string, wanted: readonly string[]): string[] {
  const tests = (JSON.parse(json) as { tests?: ShownTest[] }).tests ?? [];
  const seen = new Set(tests.flatMap(labelsOf));
  return wanted.filter((l) => !seen.has(l));
}

/**
 * Red unless every module label in `labels` selects at least one test that `filter` (the run's
 * own exclusions, e.g. FAST's -LE) keeps: `--no-tests=error` alone passes `-L ^(net|proc)$`
 * while proc has none, or only slow ones the run leaves out.
 */
export async function needTestedLabels(
  run: Runner,
  root: string,
  preset: string,
  labels: readonly string[],
  script: string,
  filter: readonly string[] = [],
): Promise<void> {
  if (labels.length === 0) return;
  const missing = untestedLabels(await listTests(run, root, preset, script, filter), labels);
  if (missing.length > 0)
    throw red(
      `${script}: no test this run selects is tagged ${missing.map((m) => `[${m}]`).join(' ')}${filter.length > 0 ? ` (${filter.join(' ')})` : ''}, so the change is untested: tag the module's TEST_CASEs in tests/<module>_test.cpp, or run bin/check on the files`,
    );
}

/** A commented-out case is no case. */
const uncommented = (source: string): string => source.replace(/^[ \t]*\/\/.*$/gm, '');

/**
 * The names of the TEST_CASEs (and TEST_CASE_METHODs) in a Catch2 source: adjacent string
 * literals joined.
 */
export function caseNames(source: string): string[] {
  const names: string[] = [];
  const code = uncommented(source);
  for (const m of code.matchAll(
    /\bTEST_CASE(?:\(|_METHOD\(\s*[\w:<>]+\s*,)\s*((?:"(?:[^"\\]|\\.)*"\s*)+),/g,
  )) {
    const literals = [...(m[1] ?? '').matchAll(/"((?:[^"\\]|\\.)*)"/g)];
    names.push(literals.map((l) => (l[1] ?? '').replace(/\\(.)/g, '$1')).join(''));
  }
  return names;
}

/**
 * The 1-based numbers in the list `json` (listTests; for `-I 0,0,0,<n>,…`) of the cases named
 * `names` under `prefix` (catch_discover_tests' TEST_PREFIX), and the names it does not have.
 */
export function casesIn(
  json: string,
  prefix: string,
  names: readonly string[],
): { numbers: number[]; missing: string[] } {
  const tests = (JSON.parse(json) as { tests?: ShownTest[] }).tests ?? [];
  const index = new Map(tests.map((t, i) => [t.name ?? '', i + 1]));
  const numbers: number[] = [];
  const missing: string[] = [];
  for (const name of names) {
    const n = index.get(prefix + name);
    if (n === undefined) missing.push(name);
    else numbers.push(n);
  }
  return { numbers: numbers.sort((a, b) => a - b), missing };
}

/** Everything that declares a case: Catch2's macros, and a file that registers its own (AutoReg). */
const CASE_MACRO =
  /\b(?:(?:TEST_CASE\w*|SCENARIO\w*|TEMPLATE_\w*TEST_CASE\w*)\s*\(|Catch::AutoReg\b)/g;

/** The names of a source's cases; undefined when it has one that caseNames cannot name. */
function allNames(source: string): string[] | undefined {
  const names = caseNames(source);
  const macros = [...uncommented(source).matchAll(CASE_MACRO)].length;
  return names.length < macros ? undefined : names;
}

export interface Narrowed {
  /** The modules that run whole. */
  readonly modules: readonly string[];
  readonly select: readonly string[];
}

/** `-I` for cases by their numbers in the list of the run's own filters. */
const byNumber = (numbers: readonly number[]): string[] => ['-I', `0,0,0,${numbers.join(',')}`];

/**
 * The ctest selection of `modules` and of single test files (`files`: path to source), which can
 * break nothing but their own cases: a module where only such files changed runs those cases, not
 * all of it (461 in [app]). Whole it runs when a case cannot be told by its name in `all` (every
 * test), or when none is in `kept` (what the run's filters leave, listTests): the change is never
 * green untested.
 */
export function narrowed(
  all: string,
  kept: string,
  modules: readonly string[],
  files: ReadonlyMap<string, string>,
): Narrowed {
  const whole = new Set(modules);
  const own = new Set<number>();
  for (const [path, source] of files) {
    const module = moduleOf(path);
    if (module === undefined || whole.has(module)) continue;
    const names = allNames(source) ?? [''];
    const { numbers } = casesIn(kept, '', names);
    if (casesIn(all, '', names).missing.length > 0 || numbers.length === 0) whole.add(module);
    else for (const n of numbers) own.add(n);
  }
  const sorted = [...whole].sort();
  if (own.size === 0) return { modules: sorted, select: ['-L', `^(${sorted.join('|')})$`] };
  const tests = (JSON.parse(kept) as { tests?: ShownTest[] }).tests ?? [];
  tests.forEach((t, i) => {
    if (labelsOf(t).some((l) => whole.has(l))) own.add(i + 1);
  });
  return { modules: sorted, select: byNumber([...own].sort((a, b) => a - b)) };
}

/** The name prefix of the end-to-end suite's ctest cases (tests/e2e/CMakeLists.txt). */
const E2E_PREFIX = 'e2e/';

/** ctest's -R or -E for that suite: by name, because a few lol_tests cases carry the e2e tag too. */
export const E2E_CASES = `^${E2E_PREFIX}`;

/** What the suite runs: the fake MCP server is built with its test binary. */
export const E2E_TARGETS = ['lol', 'lol_e2e_tests'] as const;

/**
 * The ctest selection for e2eScope's answer: every e2e case but the slow ones for 'all'; else the
 * cases of the changed files by number, slow ones included. A case of those files that ctest does
 * not list is red: the change would otherwise go ungraded. A file with a case caseNames cannot
 * name runs every e2e case, slow ones included: one of them is the changed case. undefined when
 * there is nothing to run. `filters` are the run's own (listTests); that they leave none is red.
 */
export async function e2eSelection(
  run: Runner,
  root: string,
  preset: string,
  scope: readonly string[] | 'all',
  script: string,
  filters: readonly string[],
): Promise<string[] | undefined> {
  if (scope === 'all') return ['-L', 'e2e', '-LE', 'slow'];
  const sources = scope.map((f) => readFileSync(join(root, f), 'utf8'));
  // A case caseNames cannot name (SCENARIO, TEMPLATE_TEST_CASE, an AutoReg per recorded replay, …):
  // the whole suite, never a silent nothing.
  const each = sources.map(allNames);
  if (each.includes(undefined)) return ['-L', 'e2e'];
  const names = each.flatMap((n) => n ?? []);
  if (names.length === 0) return undefined;
  const { missing } = casesIn(await listTests(run, root, preset, script), E2E_PREFIX, names);
  if (missing.length > 0)
    throw red(
      `${script}: ctest lists no e2e case named ${missing.map((m) => `"${m}"`).join(', ')}: rebuild lol_e2e_tests, or rename the case to plain text`,
    );
  const kept = await listTests(run, root, preset, script, filters);
  const { numbers } = casesIn(kept, E2E_PREFIX, names);
  if (numbers.length === 0)
    throw red(`${script}: ${filters.join(' ')} leaves out every e2e case that changed`);
  return byNumber(numbers);
}

/** A whole ctest run past this is stuck: each case has its own timeout (120 s, e2e 300 s). */
export const TESTS_LIMIT_MS = 60 * 60_000;

/** The file in a run's log dir that lists each rerun's verdict, one line per case. */
export const RERUNS = 'reruns.txt';

/** `text` as a regular expression of ctest's that matches it alone. */
const literal = (text: string): string => text.replace(/[\\^$.|?*+()[\]]/g, '\\$&');

/** Reruns of red cases a step may make: a broken build fails hundreds, and that is not flakiness. */
const MAX_RERUNS = 5;

/**
 * A ctest step; when it is red, each failed case (up to MAX_RERUNS) runs once more alone and the
 * output (and RERUNS in the log dir) says "<case>: passes alone: flaky" or "<case>: fails alone
 * too". The step stays red
 * either way: a flaky test is a bug to fix, never a silent retry.
 */
export async function ctestStep(
  steps: Steps,
  run: Runner,
  root: string,
  preset: string,
  name: string,
  argv: readonly string[],
  options: StepOptions = {},
): Promise<void> {
  try {
    await steps.step(name, argv, { limitMs: TESTS_LIMIT_MS, ...options });
  } catch (error) {
    if (!(error instanceof ScriptExit) || error.code !== EXIT.red) throw error;
    const { failed } = await ctestResult(steps.logFor(name) ?? '');
    for (const entry of failed.slice(0, MAX_RERUNS)) {
      // "<n> - <name> (<how>)", then the case's labels when ctest is newer than 3.28.
      const m = /^\d+ - (.*) \([^)]*\)[^)]*$/.exec(entry);
      if (m === null) continue;
      // By name: the number ctest prints is of a list without what the step's -E left out.
      const alone = [
        ...['ctest', '--preset', preset, '--output-on-failure', '--no-tests=error'],
        ...['-R', `^${literal(m[1] ?? '')}$`],
      ];
      // In the same conditions: a case that fails for them is not flaky.
      const again = await run(options.bareBox === true ? bareBox(alone) : alone, {
        cwd: root,
        fds: steps.locks.map((l) => l.fd),
        ...(options.env === undefined ? {} : { env: options.env }),
      });
      const verdict = `${m[1]}: ${again.code === 0 ? 'passes alone: flaky' : 'fails alone too'}`;
      steps.say(verdict);
      // The run's log dir (tmp/lol/check/last/): CI's job summary lists the file.
      appendFileSync(join(steps.logs, RERUNS), `${verdict}\n`);
    }
    throw error;
  }
}
