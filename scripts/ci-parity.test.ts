// CI and the local gate cannot drift: every CI job is either a leg bin/ci reproduces exactly, or a
// named job that grades nothing; each leg runs bin/check and nothing else builds; together the
// legs run every bin/check stage once per compiler and every tidy shard once.
import { describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { STAGES, TSAN_LABELS } from './check';
import { CI_SCRIPT_JOBS, planFor, RELEASE_JOBS, WORKFLOW, webPlanFor } from './ci';
import { LLVM_MAJOR, TIDY_MAJOR } from './lib/llvm';
import { PINNED_TOOLS } from './lib/pinned-tools';
import { parseWebPart } from './lib/web';
import { WEB_DOCUMENT } from './lib/web-stage';
import { jobBody, jobIds, jobRuns, parseLegs, parseMacosLegs, parseWebLegs } from './lib/workflow';
import { CI_GCC, ciClang } from './syntax';

const root = join(import.meta.dir, '..');
const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
const legs = parseLegs(workflow);
const webLegs = parseWebLegs(workflow);
const macosLegs = parseMacosLegs(workflow);
/** The jobs whose matrix is the legs. */
const LEG_JOBS = ['build', 'web'];

/** Jobs without a bin/ci line, and why each may exist. */
const NOT_LEGS: Record<string, string> = {
  changes: 'path filter: decides whether the legs run',
  action:
    'action.yml on a real runner, which only GitHub has; its cases are scripts/action.test.ts',
  'web-verdict':
    "folds the web legs' documents into the verdict bin/check --only web gives on one machine",
  check: 'the one required check: aggregates the legs',
  stop: 'ends a pull request run whose lint is red: grades nothing',
  nightly: 'files an issue when the nightly is red or missing: grades nothing',
};

/** Pure, so the failing path is testable: the jobs that are neither a leg's job nor allowed. */
export const unmappedJobs = (ids: readonly string[], legJobs: readonly string[]): string[] =>
  ids.filter((id) => !legJobs.includes(id) && !(id in NOT_LEGS) && !(id in CI_SCRIPT_JOBS));

describe('every CI job maps to bin/ci or is a named non-grading job', () => {
  test('an unknown job is reported', () => {
    expect(unmappedJobs(['changes', 'build', 'lint', 'new'], ['build'])).toEqual(['new']);
  });

  test('a script job runs exactly what bin/ci runs for it', () => {
    for (const [job, argv] of Object.entries(CI_SCRIPT_JOBS)) {
      const runs = jobRuns(workflow, job).filter((r) => /^(bin|ci)\/(?!setup$)/.test(r));
      expect({ job, runs: runs.length }).toEqual({ job, runs: 1 });
      expect(`${runs[0]} `).toStartWith(`${argv.join(' ')} `);
    }
  });

  test('the required check waits for every job that grades a PR', () => {
    const needs = /needs: \[(.*)\]/.exec(jobBody(workflow, 'check'))?.[1]?.split(', ') ?? [];
    const grading = jobIds(workflow).filter(
      (id) => !['check', 'nightly', 'fuzz', 'stop'].includes(id),
    );
    expect(needs.sort()).toEqual(grading.sort());
    // And reads each one's result.
    for (const id of needs)
      expect(jobBody(workflow, 'check')).toContain(['${{ ', `needs.${id}.result`, ' }}'].join(''));
  });

  test('the workflow has no unmapped job', () => {
    expect(unmappedJobs(jobIds(workflow), LEG_JOBS)).toEqual([]);
    expect(legs.length).toBeGreaterThan(0);
  });
});

describe('the legs', () => {
  test('the build job runs bin/check with the leg args and shard, and nothing else builds', () => {
    // GitHub expressions, matched as text.
    const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');
    expect(workflow).toContain(`run: bin/check ${expr('matrix.args')}`);
    expect(workflow).toContain(`LOL_TIDY_SHARD: ${expr("matrix.shard || '1/1'")}`);
    expect(workflow).toContain(`LOL_TEST_PART: ${expr("matrix.part || '1/1'")}`);
    expect(workflow).not.toMatch(/run: .*\b(cmake|ctest|bin\/tidy|bun test)\b/);
  });

  test("bin/check's public-tree step gets the private words from the Actions secret", () => {
    const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');
    const step = jobBody(workflow, 'lint')
      .split('- run: bin/check ')[1]
      ?.split(/\n\s+- /)[0];
    // A live mapping on its own line: a commented-out one does not count.
    const binding = `PUBLIC_TREE_PRIVATE_WORDS: ${expr('secrets.PUBLIC_TREE_PRIVATE_WORDS')}`;
    expect(step?.split('\n').some((l) => l.trim() === binding)).toBe(true);
  });

  test('bin/ci hands bin/check exactly the leg', () => {
    const last = legs.find((l) => l.name === 'tidy-8');
    expect(last && planFor(last)).toEqual({
      argv: ['bin/check', '--only', 'tidy'],
      env: { CC: 'clang-19', CXX: 'clang++-19', LOL_TIDY_SHARD: '8/8', LOL_TEST_PART: '1/1' },
    });
  });

  test('together: every stage, asan on both compilers, e2e under ASan once a PR, every tidy shard once', () => {
    // The stages each leg runs, from its bin/check arguments.
    const runs = (args: readonly string[]): string[] => {
      const list = (args[1] ?? '').split(',');
      if (args[0] === '--only') return list;
      if (args[0] === '--skip') return STAGES.filter((s) => !list.includes(s));
      return [...STAGES];
    };
    const alone = runs(CI_SCRIPT_JOBS['lint']?.slice(1) ?? []);
    expect(alone).toEqual(['public-tree', 'format', 'scripts']);
    const built = STAGES.filter((s) => !alone.includes(s) && s !== 'web'); // web: below
    for (const stage of built) expect(legs.some((l) => runs(l.args).includes(stage))).toBe(true);
    // asan is the stage whose verdict depends on the compiler; the rest are the same code.
    // On each, the legs that share it have every part of the tests' files once.
    const asan = legs.filter((l) => runs(l.args).includes('asan'));
    const compilers = [...new Set(asan.map((l) => l.cxx))].sort();
    expect(compilers).toEqual(['clang++-19', 'g++-14', 'g++-16']);
    for (const cxx of compilers) {
      const parts = asan.filter((l) => l.cxx === cxx).map((l) => l.part);
      expect(parts.sort()).toEqual(parts.map((_, i) => `${i + 1}/${parts.length}`));
    }
    for (const leg of legs.filter((l) => !runs(l.args).includes('asan')))
      expect(leg.part).toBe('1/1');
    // Every other stage runs exactly once on a PR, except tidy, which runs once per shard.
    const pr = legs.filter((l) => !l.nightly);
    for (const stage of built.filter((s) => s !== 'asan' && s !== 'tidy'))
      expect({ stage, legs: pr.filter((l) => runs(l.args).includes(stage)).length }).toEqual({
        stage,
        legs: 1,
      });
    // The nightly adds the end-to-end suite on the release compiler, and a newer GCC than CI's.
    const e2e = legs.filter((l) => runs(l.args).includes('e2e'));
    expect(e2e.map((l) => `${l.cxx} ${l.nightly ? 'nightly' : 'PR'}`).sort()).toEqual([
      'clang++-19 PR',
      'g++-14 nightly',
    ]);
    expect(legs.filter((l) => l.nightly).map((l) => `${l.cxx} ${l.args.join(' ')}`)).toEqual([
      'g++-14 --only e2e',
      'g++-16 --only asan',
      'g++-16 --only asan',
    ]);
    // k/n on every tidy leg, n = the number of tidy legs, each k once: no TU is left unlinted.
    const tidy = legs.filter((l) => l.args.join(' ') === '--only tidy');
    expect(tidy.length).toBeGreaterThan(0);
    for (const leg of tidy) expect(Number(leg.shard.split('/')[1])).toBe(tidy.length);
    expect(tidy.map((l) => Number(l.shard.split('/')[0])).sort((a, b) => a - b)).toEqual(
      Array.from({ length: tidy.length }, (_, i) => i + 1),
    );
  });
});

describe('cmake/test_part.cmake: the tests a leg builds (LOL_TEST_PART)', () => {
  const files = readdirSync(join(root, 'tests')).filter((f) => f.endsWith('_test.cpp'));
  const script = `
file(GLOB LOL_TEST_SOURCES "\${ROOT}/tests/*_test.cpp")
include("${root}/cmake/test_part.cmake")
foreach(file IN LISTS LOL_TEST_SOURCES)
  get_filename_component(name \${file} NAME)
  message(STATUS \${name})
endforeach()
message(STATUS "e2e \${LOL_TEST_PART_E2E}")
`;
  /** The files of a part, and whether the end-to-end suite is built with it; undefined: refused.
   * `sanitize` as the preset has it, `tree` with the tests/ it is asked about. */
  function part(
    text: string | undefined,
    sanitize = '',
    tree = root,
  ): { files: string[]; e2e: boolean } | undefined {
    const dir = mkdtempSync(join(tmpdir(), 'lol-test-part-'));
    try {
      writeFileSync(join(dir, 'part.cmake'), script);
      const env = { ...process.env, LOL_TEST_PART: text };
      const given = [`-DROOT=${tree}`, `-DLOL_SANITIZE=${sanitize}`];
      const r = Bun.spawnSync(['cmake', ...given, '-P', join(dir, 'part.cmake')], { env });
      if (r.exitCode !== 0) return undefined;
      const lines = [...r.stdout.toString().matchAll(/^-- (.*)$/gm)].map((m) => m[1] ?? '');
      return { files: lines.slice(0, -1), e2e: lines.at(-1) === 'e2e ON' };
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  test('no part, one that is none: everything, and refused', () => {
    expect(part(undefined)).toEqual({ files: files.sort(), e2e: true });
    expect(part('1/1')).toEqual({ files: files.sort(), e2e: true });
    for (const bad of ['3/2', '0/2', 'x', '1/2/3']) expect(part(bad)).toBeUndefined();
  });

  test('the unit tests alone, and the end-to-end suite alone', () => {
    expect(part('unit')).toEqual({ files: files.sort(), e2e: false });
    expect(part('e2e')).toEqual({ files: ['process_setup_test.cpp'], e2e: true });
  });

  test("the legs' parts: each file in one, the setup in all, the end-to-end suite's in the last", () => {
    const split = legs.filter((l) => l.part !== '1/1');
    const compilers = [...new Set(split.map((l) => l.cxx))].sort();
    expect(compilers).toEqual(['clang++-19', 'g++-14', 'g++-16']);
    // Every compiler's machines take the same parts: k/n for each k, held above.
    const parts = split.filter((l) => l.cxx === compilers[0]).map((l) => part(l.part));
    expect(split).toHaveLength(compilers.length * parts.length);
    const setup = 'process_setup_test.cpp';
    const cases = parts.flatMap((p) => p?.files.filter((f) => f !== setup) ?? []);
    expect(cases.sort()).toEqual(files.filter((f) => f !== setup));
    // macOS's two machines take the same halves.
    expect(macosLegs.filter((m) => !m.nightly)).toEqual(
      parts.map((_, i) => ({
        name: String(i + 1),
        part: `${i + 1}/${parts.length}`,
        args: '',
        nightly: false,
      })),
    );
    for (const p of parts) expect(p?.files).toContain(setup);
    expect(parts.map((p) => p?.e2e)).toEqual(parts.map((_, i) => i === parts.length - 1));
  });

  // Failure first: one machine had the slow cases of its half and the whole end-to-end suite on top of
  // its fast tests, and ended nine whole runs of twelve (744 s, median).
  test('macOS at night: every test the fast ones leave out, each on one of two more machines', () => {
    const night = macosLegs.filter((m) => m.nightly);
    expect(night).toEqual([
      { name: 'slow', part: 'unit', args: "-L 'slow|e2e|fuzz'", nightly: true },
      { name: 'e2e', part: 'e2e', args: '-R ^e2e/', nightly: true },
    ]);
    const job = jobBody(workflow, 'macos');
    const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');
    expect(job).toContain(`include: ${expr('fromJSON(needs.changes.outputs.macos)')}`);
    expect(job).toContain(`name: macos (${expr('matrix.macos')})`);
    expect(job).toContain(`LOL_TEST_PART: ${expr('matrix.part')}`);
  });

  // Failure first: TSan's leg compiled all 251 files and ran cases of 61.
  test("TSan's build: each file with a case its stage runs, and no tag where nobody looks", () => {
    const tag = new RegExp(`\\[(${TSAN_LABELS})\\]`);
    const inTests = [...new Bun.Glob('**/*.{cpp,hpp}').scanSync(join(root, 'tests'))]
      .filter((f) => !f.startsWith('e2e/')) // a program of its own, built whole
      .filter((f) => tag.test(readFileSync(join(root, 'tests', f), 'utf8')));
    // A tag in a header (support/x.hpp) would be in this list and in no build.
    expect(part('1/1', 'thread')?.files).toEqual([...inTests, 'process_setup_test.cpp'].sort());
    expect(part('1/1', 'address,undefined')?.files).toEqual(files.sort());
  });

  test("a file that gains the tag is in TSan's build, and nobody edits a list", () => {
    const tree = mkdtempSync(join(tmpdir(), 'lol-tsan-tests-'));
    try {
      mkdirSync(join(tree, 'tests'));
      const write = (name: string, tags: string): void =>
        writeFileSync(join(tree, 'tests', name), `TEST_CASE("é; a", "${tags}") {}\n`);
      write('process_setup_test.cpp', '');
      write('a_test.cpp', '[net]');
      write('b_test.cpp', '[agent][e2e]');
      const setup = 'process_setup_test.cpp';
      expect(part('1/1', 'thread', tree)?.files).toEqual(['b_test.cpp', setup]);
      write('a_test.cpp', '[net][concurrency]');
      expect(part('1/1', 'thread', tree)?.files).toEqual(['a_test.cpp', 'b_test.cpp', setup]);
    } finally {
      rmSync(tree, { recursive: true, force: true });
    }
  });
});

describe("web/'s legs", () => {
  const job = jobBody(workflow, 'web');
  const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');

  test('the web job runs bin/check with the part bin/ci gives it, on what changes chose', () => {
    expect(webPlanFor({ name: 'web-x', part: 'live' }).argv.join(' ')).toBe('bin/check --only web');
    expect(jobRuns(workflow, 'web').filter((r) => r.startsWith('bin/'))).toEqual([
      'bin/check --only web',
    ]);
    expect(job).toContain(`LOL_WEB_PART: ${expr('matrix.part')}`);
    expect(job).toContain(`include: ${expr('fromJSON(needs.changes.outputs.web)')}`);
    expect(job).toContain(`path: tmp/lol/check/last/${WEB_DOCUMENT}`);
    // The verdict's artifact pattern takes every leg's document and no other.
    expect(webLegs.every((l) => l.name.startsWith('web-'))).toBe(true);
    expect(jobBody(workflow, 'web-verdict')).toContain('pattern: web-*, path: tmp/lol/web-parts');
  });

  test("every step of web/'s gate is in one part, every slice of it in one leg", () => {
    const gate = JSON.parse(readFileSync(join(root, 'web/x.verify.json'), 'utf8')) as {
      steps: string[];
      skip?: Record<string, string>;
    };
    const parts = webLegs.map((l) => parseWebPart(l.part));
    expect(parts).not.toContain(undefined);
    const slices = new Map<string, string[]>();
    for (const part of parts) {
      const key = part?.steps.join(',') ?? '';
      slices.set(key, [...(slices.get(key) ?? []), part?.shard ?? '1/1']);
    }
    for (const [steps, shards] of slices) {
      const want = shards.map((_, i) => `${i + 1}/${shards.length}`);
      expect({ steps, shards: shards.sort() }).toEqual({ steps, shards: want });
    }
    const steps = [...slices.keys()].flatMap((key) => key.split(','));
    // roadmap reads this framework's own plan: x verify has the step and no app names it.
    const wanted = [...gate.steps, ...Object.keys(gate.skip ?? {}), 'roadmap'];
    expect(steps.sort()).toEqual([...new Set(wanted)].sort());
  });
});

describe('release.yml jobs bin/ci reproduces', () => {
  const release = readFileSync(join(root, '.github', 'workflows', 'release.yml'), 'utf8');
  test('each runs exactly the command bin/ci runs, and publishing waits for the bench', () => {
    for (const [job, argv] of Object.entries(RELEASE_JOBS)) {
      const runs = jobRuns(release, job.replace(/^release-/, ''));
      expect(runs).toEqual([argv.join(' ')]);
    }
    expect(jobBody(release, 'publish')).toContain('needs: [old-update, bench]');
  });
});

describe('tool versions', () => {
  test('the GCC the scoped gate looks for a stand-in for, and its Clang, are what CI builds with', () => {
    const cxx = legs.filter((l) => !l.nightly).map((l) => l.cxx);
    const clang = ciClang((name) => name).cxx;
    expect(new Set(cxx)).toEqual(new Set([`g++-${CI_GCC}`, clang ?? '']));
  });

  test('CI installs the LLVM majors the local gate pins, for every LLVM tool and Clang leg', () => {
    // The whole step: the packages are chosen per leg there.
    const install = workflow.split('- name: Choose tools')[1]?.split(/\n\s+- /)[0] ?? '';
    expect(install).toContain(`clang-${LLVM_MAJOR}`);
    expect(PINNED_TOOLS['clang-format'].version).toStartWith(`${LLVM_MAJOR}.`);
    const majors = (tools: RegExp) =>
      new Set([...install.matchAll(tools)].map((m) => Number(m[1])));
    expect(majors(/clang(?:-rt)?-(\d+)/g)).toEqual(new Set([LLVM_MAJOR]));
    expect(majors(/clang-tidy-(\d+)/g)).toEqual(new Set([TIDY_MAJOR]));
    for (const leg of legs.filter((l) => l.cxx.startsWith('clang')))
      expect(leg.cxx).toBe(`clang++-${LLVM_MAJOR}`);
  });
});

/**
 * The `uses:` lines not pinned to a full commit sha with its release in a comment. A tag can be
 * moved to other code; a sha cannot, and the release workflow signs with what these actions run.
 */
export const unpinnedActions = (text: string): string[] =>
  [...text.matchAll(/^\s*(?:- )?uses: (.*)$/gm)]
    .map((m) => (m[1] ?? '').trim())
    .filter((ref) => !/^[\w.-]+\/[\w./-]+@[0-9a-f]{40} # v\d+\.\d+\.\d+$/.test(ref))
    .filter((ref) => !/^\.\//.test(ref)); // this commit's own, or what the job made

/** The files GitHub runs as workflows: both extensions count. */
export const workflowFiles = (names: readonly string[]): string[] =>
  names.filter((f) => /\.ya?ml$/.test(f));

describe('every action is pinned to a commit', () => {
  test('a .yaml workflow is checked like a .yml one', () => {
    expect(workflowFiles(['ci.yml', 'nightly.yaml', 'README.md', 'x.yml.bak'])).toEqual([
      'ci.yml',
      'nightly.yaml',
    ]);
  });

  test('a tag, a short sha or a sha without its release is reported', () => {
    const text = [
      '      - uses: actions/checkout@v7',
      '        uses: actions/cache/save@55cc834',
      '      - uses: oven-sh/setup-bun@0c5077e51419868618aeaa5fe8019c62421857d6',
      '      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1',
      '    uses: ./.github/workflows/ci.yml',
    ].join('\n');
    expect(unpinnedActions(text)).toEqual([
      'actions/checkout@v7',
      'actions/cache/save@55cc834',
      'oven-sh/setup-bun@0c5077e51419868618aeaa5fe8019c62421857d6',
    ]);
  });

  test('in every workflow', () => {
    const dir = join(root, '.github', 'workflows');
    for (const file of workflowFiles(readdirSync(dir))) {
      expect({ file, unpinned: unpinnedActions(readFileSync(join(dir, file), 'utf8')) }).toEqual({
        file,
        unpinned: [],
      });
    }
  });
});
