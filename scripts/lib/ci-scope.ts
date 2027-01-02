// Which CI legs a change can break: the one answer for CI's `changes` job (scripts/ci-scope.ts)
// and for `bin/ci --list` on a laptop. It fails closed: a path it does not know, no base to diff
// against, the nightly or a run by hand, run every leg. Pure: the callers read git and the tree.

import { posix } from 'node:path';
import { isTooling } from './includes';
import { isLinted, TRIPLETS, tidyScope } from './scope';
import { breaksWeb, WEB_GATE_FILES } from './web';
import type { Leg, MacosLeg, WebLeg } from './workflow';

/** The leg of bench/selftest, the eval harness and the kernel bench. */
export const BENCH_LEG = 'bench';

/** Files per clang-tidy leg: past this a second runner (its LLVM install, its configure) pays. */
export const TIDY_FILES_PER_LEG = 40;

/** Prose and repo metadata that no build leg reads; the lint job's public-tree stage scans them. */
const PROSE =
  /^(docs\/|\.claude\/|\.dz\/|site\/|LICENSE$|\.gitignore$|\.editorconfig$|\.gitattributes$)|^[^/]*\.md$/;

/** C++ tests, their fixtures and the pages they read: every build leg but bench, which reads none. */
const TESTS = /^tests\/|^docs\/(guide\/recipes|idea\/15-contracts|tool-inventory)\.md$/;

/** The release bench's numbers and scripts: the bench leg grades them, no test binary opens one
 * (ci-scope.test.ts reads what they open: the kernel bench's budgets and its self-test). */
const BENCH = /^bench\/(?!kernels(\.json|_selftest)$)(?!.*\.[ch]pp$)/;

/**
 * The scripts the build legs themselves run (bin/check and what it starts, bin/setup, bin/tidy,
 * macOS's bin/test, ci/apt-tools.sh, which installs every leg's tools) and the workflow that
 * defines the legs: a change there can break a leg, so it runs every leg. Other scripts (pr-*,
 * doctor, integrate, …), the other workflows and the release scripts in ci/ are graded by the lint
 * job's scripts stage alone.
 */
export const GATE_ENTRY_POINTS = [
  '.github/workflows/ci.yml',
  'bin/check',
  'bin/check-public-tree',
  'bin/lib.sh',
  'bin/setup',
  'bin/test',
  'bin/tidy',
  'ci/apt-tools.sh',
  'ci/llvm-apt.sh',
  'scripts/check.ts',
  'scripts/check-public-tree.ts',
  'scripts/ci-scope.ts',
  'scripts/deps.ts',
  'scripts/eval-tests.ts',
  'scripts/lib/llvm.ts',
  'scripts/shard-run.ts',
  'scripts/test.ts',
  'scripts/tidy.ts',
] as const;

/** Every .ts the entry points import, transitively (relative imports), entry points included; not
 * package.json, whose tools are the lint job's. */
export function gateFiles(read: (path: string) => string | undefined): Set<string> {
  const seen = new Set<string>();
  const queue: string[] = [...GATE_ENTRY_POINTS];
  while (queue.length > 0) {
    const file = queue.pop() ?? '';
    if (seen.has(file)) continue;
    seen.add(file);
    if (!file.endsWith('.ts')) continue;
    const text = read(file) ?? '';
    for (const m of text.matchAll(/(?:from|import)\s+'(\.{1,2}\/[^']+)'/g)) {
      const target = posix.normalize(posix.join(posix.dirname(file), m[1] ?? ''));
      if (target.endsWith('.json')) continue;
      queue.push(target.endsWith('.ts') ? target : `${target}.ts`);
    }
  }
  return seen;
}

export type Kind = 'prose' | 'tooling' | 'web' | 'bench' | 'tests' | 'code';

/** What a changed path outside the gate's own scripts can break, from least to most. */
export function kindOf(path: string): Kind {
  // web/ and lol share no build: what one side's legs grade cannot break the other's.
  if (breaksWeb(path) || WEB_GATE_FILES.has(path)) return 'web';
  if (TESTS.test(path)) return 'tests';
  if (PROSE.test(path)) return 'prose';
  if (isTooling(path) && !TRIPLETS.test(path)) return 'tooling';
  if (BENCH.test(path)) return 'bench';
  return 'code';
}

/** Can a changed path make an object or a clang-tidy result a new one? When none does, main's caches
 * hold all there is (scripts/ci-warm.ts). A path nobody listed might. */
export const compiles = (path: string): boolean =>
  ['code', 'tests'].includes(kindOf(path)) &&
  !/^(docs|evals)\//.test(path) &&
  (!/^(tests|bench)\//.test(path) ||
    /\.([ch]pp|cmake)$|\/(CMakeLists\.txt|\.clang-tidy)$/.test(path));

export interface ScopeInputs {
  /** GITHUB_EVENT_NAME, or 'local' for bin/ci on a laptop. */
  readonly event: string;
  /** Changed (and new) paths against the base; undefined when there is no base. */
  readonly changed: readonly string[] | undefined;
  readonly deleted: readonly string[];
  readonly sources: ReadonlyMap<string, string>;
  readonly gate: ReadonlySet<string>;
}

export interface LegChoice {
  readonly leg: Leg;
  /** Runs, or is skipped for `why`. */
  readonly runs: boolean;
  readonly why: string;
}

export interface CiScope {
  readonly legs: readonly LegChoice[];
  /** web/'s legs: all of them run, or none; x verify merge folds nothing less than the whole gate. */
  readonly web: { readonly runs: boolean; readonly why: string };
  /** The nightly or a run by hand: what only they run is in it. */
  readonly atNight: boolean;
  /** One line: why this set. */
  readonly why: string;
}

const tidyLeg = (leg: Leg): number | undefined => {
  const m = /^tidy-(\d+)$/.exec(leg.name);
  return m === null ? undefined : Number(m[1]);
};

/** Tidy leg `leg` as one of `shards` that share `files`; undefined for another leg. */
function tidyChoice(leg: Leg, files: number, shards: number): LegChoice | undefined {
  const k = tidyLeg(leg);
  if (k === undefined) return undefined;
  if (k > shards)
    return {
      leg,
      runs: false,
      why: files === 0 ? 'no C++ to lint' : `${files} file(s) need ${shards} leg(s)`,
    };
  return {
    leg: { ...leg, shard: `${k}/${shards}` },
    runs: true,
    why: `${files} file(s) to lint in ${shards} leg(s)`,
  };
}

/** How many tidy legs `files` need: none for 0, one per TIDY_FILES_PER_LEG, at most `max`. */
export const tidyLegs = (files: number, max: number): number =>
  Math.min(max, Math.ceil(files / TIDY_FILES_PER_LEG));

/** Has the leg a cache worth a run of its own on main? The bench's holds 3 MB; an end-to-end leg reads
 * another leg's and saves none. */
export const isWarmed = (leg: Leg): boolean =>
  leg.name !== BENCH_LEG && !leg.nightly && !leg.name.endsWith('-e2e');

const nightlyOnly = (leg: Leg): LegChoice => ({
  leg,
  runs: false,
  why: 'the nightly and a run by hand only',
});

/** Every leg, tidy in all its shards; the nightly ones `atNight` alone. */
export function everyLeg(legs: readonly Leg[], why: string, atNight = false): CiScope {
  return {
    legs: legs.map((leg) =>
      leg.nightly && !atNight ? nightlyOnly(leg) : { leg, runs: true, why },
    ),
    web: { runs: true, why },
    atNight,
    why: `${why}: every leg`,
  };
}

export function ciScope(legs: readonly Leg[], i: ScopeInputs): CiScope {
  if (i.event === 'schedule' || i.event === 'workflow_dispatch')
    return everyLeg(legs, `a ${i.event} run`, true);
  if (i.changed === undefined) return everyLeg(legs, 'no base to diff against');
  const touched = [...i.changed, ...i.deleted];
  const maxTidy = legs.filter((l) => tidyLeg(l) !== undefined).length;
  const toTidy = (): number =>
    tidyScope({
      scope: 'changed',
      changed: i.changed,
      deleted: i.deleted,
      sources: i.sources,
    }).filter(isLinted).length;
  const gate = touched.find((f) => i.gate.has(f) && !WEB_GATE_FILES.has(f));
  if (gate !== undefined) {
    // The legs lint the change's files, as ever: one leg proves that they still can.
    const all = everyLeg(legs, `${gate} is part of the gate`);
    const files = toTidy();
    const shards = Math.max(1, tidyLegs(files, maxTidy));
    return {
      ...all,
      legs: all.legs.map((c) => tidyChoice(c.leg, files, shards) ?? c),
      why: `${all.why}; tidy: ${files} file(s), ${shards} leg(s)`,
    };
  }
  const kinds = new Map(touched.map((f) => [f, kindOf(f)]));
  const first = (k: Kind): string | undefined => touched.find((f) => kinds.get(f) === k);
  const code = first('code');
  const tests = first('tests');
  const web = first('web');
  const bench = first('bench');
  const lintWhy = first('tooling') ?? first('prose');
  const build = code ?? tests;
  const tidyFiles = build === undefined ? 0 : toTidy();
  const shards = tidyLegs(tidyFiles, maxTidy);
  const choices = legs.map((leg): LegChoice => {
    const tidy = tidyChoice(leg, tidyFiles, shards);
    if (tidy !== undefined) return tidy;
    if (leg.nightly) return nightlyOnly(leg);
    if (leg.name === BENCH_LEG && bench !== undefined)
      return { leg, runs: true, why: `${bench} can break it` };
    if (build === undefined)
      return {
        leg,
        runs: false,
        why:
          lintWhy === undefined && web !== undefined
            ? `lint and web/'s legs grade it (${web})`
            : `only prose, numbers or scripts outside the gate (${lintWhy ?? bench ?? 'none'})`,
      };
    if (leg.name === BENCH_LEG && code === undefined)
      return { leg, runs: false, why: `only tests changed (${tests ?? ''})` };
    return { leg, runs: true, why: `${build} can break it` };
  });
  const why =
    code !== undefined
      ? `${code} is code`
      : tests !== undefined
        ? `${tests}: tests only, no bench`
        : bench !== undefined
          ? `${bench}: the bench alone`
          : touched.length === 0
            ? 'nothing changed: lint only'
            : lintWhy !== undefined
              ? `${lintWhy}: prose or scripts outside the gate, lint only`
              : 'no C++ changed';
  return {
    legs: choices,
    web:
      web === undefined
        ? { runs: false, why: 'nothing web/ reads changed' }
        : { runs: true, why: `${web} can break it` },
    atNight: false,
    why: `${why}; tidy: ${tidyFiles} file(s), ${shards} leg(s)${web === undefined ? '' : `; web: ${web}`}`,
  };
}

/** What each job with a matrix runs. */
export interface Matrices {
  readonly legs: readonly Leg[];
  readonly web: readonly WebLeg[];
  readonly macos: readonly MacosLeg[];
}

/** The scope's legs, and of the `others` all of web/'s or none, and macOS's machines when GCC's first
 * leg runs: they grade the same code. */
export function matrices(scope: CiScope, others: Omit<Matrices, 'legs'>): Matrices {
  const legs = scope.legs.filter((c) => c.runs).map((c) => c.leg);
  const gcc = legs.some((l) => l.name === 'gcc-14-1');
  return {
    legs,
    web: scope.web.runs ? others.web : [],
    macos: gcc ? others.macos.filter((m) => scope.atNight || !m.nightly) : [],
  };
}

/** A matrix as ci.yml's jobs want it: args one string, the shard always set. */
export const legsJson = (legs: readonly Leg[]): string =>
  JSON.stringify(
    legs.map(({ name, cc, cxx, args, shard, part }) => ({
      name,
      cc,
      cxx,
      args: args.join(' '),
      shard,
      part,
    })),
  );

export const macosJson = (legs: readonly MacosLeg[]): string =>
  JSON.stringify(legs.map(({ name, part, args }) => ({ macos: name, part, args })));

/** The names of ci.yml's jobs. */
export const legJob = (leg: { readonly name: string }): string => `bin/check (${leg.name})`;
export const macosJob = (leg: MacosLeg): string => `macos (${leg.name})`;

/**
 * What a run by hand still has to run when a pull request's run on the same files has `jobs`. Never
 * a clang-tidy leg, which reads every file here and the change's there; and web/'s legs all or none,
 * as their verdict wants every part.
 */
export function without(m: Matrices, jobs: ReadonlySet<string>): Matrices {
  return {
    legs: m.legs.filter((l) => tidyLeg(l) !== undefined || !jobs.has(legJob(l))),
    web: m.web.every((l) => jobs.has(legJob(l))) ? [] : m.web,
    macos: m.macos.filter((l) => !jobs.has(macosJob(l))),
  };
}
