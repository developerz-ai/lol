// bin/doctor [--prune]: is this checkout and box fit to build lol? Run it after a reboot, a
// toolchain upgrade, or when a build fails for no reason in the diff. Read-only unless --prune.

import { existsSync, lstatSync, readFileSync, statfsSync, statSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, relative } from 'node:path';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import { BUILD_LOCK, DEPS_RECORD, dependencySet } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { EXIT, main, ScriptExit, usage } from './lib/exit';
import { Git } from './lib/git';
import { cacheValue, scratchDir, subdirs, testDirs, vcpkgTrees } from './lib/leftovers';
import { clangTidy } from './lib/llvm';
import { tryLock } from './lib/lock';
import { PINNED_TOOLS, pinnedTool, type ToolName, type Which } from './lib/pinned-tools';
import { quotas, utcClock } from './lib/quota';
import { DAY_MS, fix, note, ok, type Report, report } from './lib/report';
import { type RunTmpOptions, runTmp, TMPFS } from './lib/run-tmp';
import { shq } from './lib/terminal';
import { cacheDir, KEEP_MS, TidyCache } from './lib/tidy-cache';
import { configureLine, NEEDS_BUN, pickCxx, vcpkgRoot } from './lib/toolchain';
import { BROWSERS } from './lib/web';
import { COMPOSE } from './lib/web-stage';

export const HELP = `Usage: bin/doctor [--prune]

Checks: the toolchain (a C++23 compiler, cmake, ninja, bun, the linters in CI's versions: clang-tidy,
clang-format, actionlint, zizmor; optional ccache, mold, gh, heavy); where the tests' files go (a disk
is slow); gh's login and GitHub's hourly quota; vcpkg (its root, the manifest's baseline, the
binary cache, the shared vcpkg_installed trees); ccache (a full one evicts what the next build
needs) and bin/tidy's cache of clean results; build dirs whose toolchain file or compiler is gone
(a cleared /tmp, an upgrade), that no preset makes, that hold another user's files (a build in docker
as root), or that nobody built in for 2 days (a seat's, LOL_SEAT: build/<preset>@<seat>, or one
configured by hand); web/'s packages, and the Docker and Chrome its gate needs; git locks left by a
killed git; .claude/worktrees whose PR merged or closed, whose pushed branch is gone from origin, or
that landed on origin/main; what killed tests left in the temp dirs and what nobody touched for 2
days in tmp/lol (named with their size, never removed); free space.
  --prune   remove what it lists as stale, each named with its size and age before it goes:
            worktrees: a clean one only (a dirty one is named and kept), and its branch only when
            the tip is kept elsewhere (origin/main, a remote branch, or the exact head GitHub
            merged); otherwise the branch stays
            clang-tidy results and shared vcpkg trees unused for 14 days
            the scripts' run logs older than a day

Exit codes: 0 healthy · 1 something to fix (each FIX line names it) · 75 git is missing`;

async function du(run: Runner, path: string): Promise<string> {
  const result = await run(['du', '-sh', path]);
  return result.stdout.split('\t')[0] ?? '?';
}

async function toolchain(r: Report, run: Runner): Promise<void> {
  r.lines.push('toolchain');
  const cxx = await pickCxx(run);
  if (cxx === undefined)
    fix(r, 'no GCC 14+ or Clang 19+: sudo apt-get install -y g++-14, or set CXX');
  else ok(r, `C++23 compiler: ${cxx.cxx}`);
  bunVersion(r);
  for (const tool of ['cmake', 'ninja']) {
    if (Bun.which(tool) === null) fix(r, `missing ${tool}: run bin/setup`);
    else ok(r, tool);
  }
  for (const tool of ['ccache', 'mold', 'gh', 'heavy']) {
    if (Bun.which(tool) === null) note(r, `optional ${tool} not found`);
    else ok(r, tool);
  }
}

export function bunVersion(r: Report, version = Bun.version, needs = NEEDS_BUN): void {
  if (Bun.semver.satisfies(version, needs)) ok(r, `bun ${version}`);
  else fix(r, `bun ${version} is too old for scripts/ (package.json wants ${needs}): bun upgrade`);
}

/** Where a test run's files would go now, and why not the tmpfs (run-tmp.ts). */
export async function testDir(r: Report, run: Runner, options: RunTmpOptions = {}): Promise<void> {
  using tmp = await runTmp(run, options);
  if (tmp.where.includes('on disk')) note(r, `tests: ${tmp.where}: several times slower`);
  else ok(r, `tests: ${tmp.where}`);
}

/** gh's login, and what is left of GitHub's hourly quotas. */
export async function github(r: Report, run: Runner, which: Which = Bun.which): Promise<void> {
  if (which('gh') === null) return; // said above
  const left = await quotas(run);
  if (left.length === 0)
    note(r, 'gh does not reach GitHub or is logged out (gh auth login): no bin/pr-*, no PR states');
  for (const { api, remaining, reset } of left)
    if (remaining === 0)
      note(r, `GitHub's hourly ${api} quota is used up; it refills at ${utcClock(reset)} UTC`);
    else ok(r, `GitHub: ${remaining} ${api} requests left until ${utcClock(reset)} UTC`);
}

/** The linters in CI's versions: bin/check refuses another one, with the line this shows. */
export async function linters(
  r: Report,
  run: Runner,
  which: Which = Bun.which,
  env: Readonly<Record<string, string | undefined>> = process.env,
): Promise<void> {
  const names = Object.keys(PINNED_TOOLS) as ToolName[];
  const looked = [
    clangTidy(run, 'bin/check', which),
    ...names.map((name) => pinnedTool(run, 'bin/check', name, { env, which })),
  ];
  for (const found of await Promise.allSettled(looked)) {
    if (found.status === 'fulfilled') ok(r, found.value);
    else if (found.reason instanceof ScriptExit) fix(r, found.reason.message);
    else throw found.reason;
  }
}

async function vcpkg(r: Report, run: Runner, roots: Roots, prune: boolean): Promise<void> {
  const root = roots.checkout;
  r.lines.push('vcpkg');
  const vroot = vcpkgRoot();
  const baseline =
    /"builtin-baseline":\s*"([0-9a-f]+)"/.exec(
      readFileSync(join(root, 'vcpkg.json'), 'utf8'),
    )?.[1] ?? '';
  if (!existsSync(join(vroot, 'vcpkg'))) fix(r, `no vcpkg at ${vroot}: run bin/setup`);
  else if ((await run(['git', '-C', vroot, 'cat-file', '-e', `${baseline}^{commit}`])).code !== 0) {
    fix(r, `vcpkg at ${vroot} lacks the baseline ${baseline.slice(0, 9)}: run bin/setup`);
  } else ok(r, `vcpkg at ${vroot} has the baseline ${baseline.slice(0, 9)}`);
  const cache = process.env['XDG_CACHE_HOME'] ?? join(process.env['HOME'] ?? '', '.cache');
  const archives = process.env['VCPKG_DEFAULT_BINARY_CACHE'] ?? join(cache, 'vcpkg', 'archives');
  if (existsSync(archives)) ok(r, `binary cache ${archives}: ${await du(run, archives)}`);
  else
    note(r, `no vcpkg binary cache yet (${archives}): the first configure builds every dependency`);
  const checkouts = (await new Git(run, root).worktrees()).map((w) => w.path);
  await vcpkgTrees(r, run, roots.vcpkgTrees, checkouts, prune);
}

const GIB_IN_KIB = 1024 * 1024;

export async function ccache(r: Report, run: Runner, which: Which = Bun.which): Promise<void> {
  r.lines.push('ccache');
  if (which('ccache') === null) {
    note(r, 'ccache not installed: every build compiles from scratch');
    return;
  }
  const stats = await run(['ccache', '--print-stats']);
  const get = (key: string): number =>
    Number(new RegExp(`^${key}\\t(\\d+)`, 'm').exec(stats.stdout)?.[1] ?? 0);
  const hits = get('direct_cache_hit') + get('preprocessed_cache_hit');
  const misses = get('cache_miss');
  const rate =
    hits + misses > 0
      ? ` (${Math.round((100 * hits) / (hits + misses))}% hit since the last --zero-stats)`
      : '';
  const size = get('cache_size_kibibyte');
  ok(r, `${Math.round(size / 1024)} MiB, ${hits} hits / ${misses} misses${rate}`);
  // Full and evicting: the presets, worktrees and seats push each other's objects out. How much
  // disk it may take is the user's call, so this only says the line.
  const max = get('max_cache_size_kibibyte'); // 0: no limit, or a ccache too old to say
  const cleanups = get('cleanups_performed');
  if (max === 0 || size < 0.95 * max || cleanups === 0) return;
  const gib = (kib: number): string => (kib / GIB_IN_KIB).toFixed(1);
  const want = Math.max(20, 2 * Math.ceil(max / GIB_IN_KIB));
  note(
    r,
    `full: ${gib(size)} of ${gib(max)} GiB, ${cleanups} cleanups so far: builds evict each other's objects and compile them again: ccache -M ${want}G`,
  );
}

/** bin/tidy's cache (scripts/lib/tidy-cache.ts). */
export async function tidyCache(
  r: Report,
  run: Runner,
  dir: string,
  prune: boolean,
): Promise<void> {
  r.lines.push('clang-tidy cache');
  if (!existsSync(dir)) {
    note(r, `none yet (${dir}): bin/tidy makes it`);
    return;
  }
  const cache = new TidyCache(dir);
  const { kept, stale } = cache.prune(KEEP_MS, false);
  ok(r, `${dir}: ${prune ? kept : kept + stale} clean results, ${await du(run, dir)}`);
  if (stale === 0) return;
  const what = `${stale} clang-tidy results unused for ${KEEP_MS / DAY_MS} days`;
  if (prune) {
    r.say(`removing ${what}`);
    cache.prune(KEEP_MS, true);
  }
  note(r, prune ? `removed ${what}` : `${what}: bin/doctor --prune`);
}

/** Build artefacts that belong under build/<preset>/, never at the repo root. */
export const ROOT_ARTEFACTS = [
  'Testing',
  'CMakeFiles',
  'CMakeCache.txt',
  'cmake_install.cmake',
  'CTestTestfile.cmake',
  'build.ninja',
  '.ninja_log',
  '.ninja_deps',
];

/** Build dirs no preset names but a script makes: bench/run.sh and ci/build-musl.sh. */
export const SCRIPT_BUILD_DIRS = ['bench', 'dist-linux'];

/** A build dir of an agent's own with nothing built in it for this long: the agent is gone. */
const IDLE_MS = 2 * DAY_MS;

/** The seat of build/<preset>@<seat> (LOL_SEAT). */
function seatOf(name: string, presets: ReadonlySet<string | undefined>): string | undefined {
  const [, preset, seat] = /^(.+)@([a-z0-9][a-z0-9-]*)$/.exec(name) ?? [];
  return presets.has(preset) ? seat : undefined;
}

/** When a run last configured, built, tested or held this build dir. */
function lastUse(dir: string): number {
  const marks = ['CMakeCache.txt', '.ninja_log', 'Testing/Temporary/LastTest.log', BUILD_LOCK, ''];
  return Math.max(
    ...marks.map((m) => statSync(join(dir, m), { throwIfNoEntry: false })?.mtimeMs ?? 0),
  );
}

/** A seat's build dir: gigabytes that only its agent uses. Named, never removed: nothing says that
 * what lies in it is only build output. */
function seatDir(r: Report, dir: string, name: string, size: string): void {
  const shown = `build/${name} (${size}): a seat's`;
  const idle = Date.now() - lastUse(dir);
  if (idle < IDLE_MS) {
    ok(r, `${shown}, last used ${Math.floor(idle / 3_600_000)} h ago`);
    return;
  }
  using lock = tryLock(join(dir, BUILD_LOCK));
  if (lock === undefined) ok(r, `${shown}, and a run holds it: in use`);
  else fix(r, `${shown}, not used for ${Math.floor(idle / DAY_MS)} days: rm -rf build/${name}`);
}

/** Does anything in `dir` belong to another user? Never to root, who can delete it all. */
async function isForeign(run: Runner, dir: string): Promise<boolean> {
  const uid = process.getuid?.() ?? 0;
  if (uid === 0) return false;
  const found = await run(['find', dir, '!', '-uid', String(uid), '-print', '-quit']);
  return found.stdout !== '';
}

export async function builds(r: Report, run: Runner, root: string): Promise<void> {
  r.lines.push('builds');
  const presets = new Set(
    [
      ...readFileSync(join(root, 'CMakePresets.json'), 'utf8').matchAll(
        /"name":\s*"([a-z0-9-]+)"/g,
      ),
    ].map((m) => m[1]),
  );
  // What ctest or cmake leave at the root when run there instead of through a preset.
  for (const stray of ROOT_ARTEFACTS) {
    if (existsSync(join(root, stray)))
      fix(r, `${stray} at the repo root (ctest/cmake run outside a preset): rm -rf ${stray}`);
  }
  const buildDir = join(root, 'build');
  const names = subdirs(buildDir).filter((name) => name !== 'vcpkg_installed');
  // Each reads a whole tree: side by side, a checkout of twenty takes as long as its largest.
  const looked = await Promise.all(
    names.map(async (name) => {
      const dir = join(buildDir, name);
      return { name, dir, size: await du(run, dir), foreign: await isForeign(run, dir) };
    }),
  );
  for (const { name, dir, size, foreign } of looked) {
    if (foreign) {
      fix(
        r,
        `build/${name} (${size}) holds another user's files (a build in docker as root?), which you cannot delete: sudo rm -rf build/${name}`,
      );
      continue;
    }
    // By its name and by the lock file only our runs leave in one.
    const ours = lstatSync(dir).isDirectory() && existsSync(join(dir, BUILD_LOCK));
    const seat = ours ? seatOf(name, presets) : undefined;
    if (seat !== undefined) {
      seatDir(r, dir, name, size);
      continue;
    }
    const cachePath = join(dir, 'CMakeCache.txt');
    if (!presets.has(name) && !SCRIPT_BUILD_DIRS.includes(name)) {
      const idle = Date.now() - lastUse(dir);
      if (existsSync(cachePath) && idle < IDLE_MS)
        ok(r, `build/${name} (${size}): by hand, last used ${Math.floor(idle / 3_600_000)} h ago`);
      else fix(r, `build/${name} (${size}) is not a preset's build dir: rm -rf build/${name}`);
      continue;
    }
    if (!existsSync(cachePath)) {
      if (!presets.has(name)) {
        ok(r, `build/${name} (${size})`); // bench/lib.sh compiles there without CMake
        continue;
      }
      note(r, `build/${name} (${size}) was never configured: ${configureLine(name)}`);
      continue;
    }
    const gone = ['CMAKE_TOOLCHAIN_FILE', 'CMAKE_CXX_COMPILER'].flatMap((key) => {
      const value = cacheValue(dir, key);
      return value !== undefined && value !== '' && !existsSync(value)
        ? [`${key} (${value}) is gone`]
        : [];
    });
    const days = Math.floor((Date.now() - statSync(cachePath).mtimeMs) / DAY_MS);
    const age = days > 0 ? `, configured ${days} day(s) ago` : '';
    const recordPath = join(dir, DEPS_RECORD);
    const recorded = existsSync(recordPath) ? readFileSync(recordPath, 'utf8').trim() : undefined;
    if (gone.length > 0)
      fix(r, `build/${name}: ${gone.join('; ')}: rm -rf build/${name} && ${configureLine(name)}`);
    else if (recorded !== undefined && recorded !== dependencySet(root))
      note(
        r,
        `build/${name} (${size}${age}) was configured for another dependency set: the next bin/test or bin/check reconfigures it from scratch`,
      );
    else ok(r, `build/${name} (${size}${age})`);
  }
}

/** web/'s packages, and what its gate (bin/check --only web) needs: only who works there misses it. */
export async function web(
  r: Report,
  run: Runner,
  root: string,
  browsers: readonly string[] = BROWSERS[process.platform] ?? [],
): Promise<void> {
  const dir = join(root, 'web');
  if (!existsSync(join(dir, 'package.json'))) return;
  r.lines.push('web');
  if (existsSync(join(dir, 'node_modules/.bin/x'))) ok(r, 'packages installed');
  else fix(r, 'web/ has no packages: (cd web && bun install)');
  const chrome = [process.env['CHROME_PATH'] ?? '', ...browsers].find((p) => existsSync(p));
  if (chrome === undefined) note(r, 'no Chrome: bin/check --only web refuses (or set CHROME_PATH)');
  else ok(r, chrome);
  const up = await run([...COMPOSE, 'ps', '--services', '--status', 'running'], { cwd: dir });
  const services = up.stdout.split('\n').filter((l) => l !== '');
  if (up.code !== 0) note(r, 'docker does not answer: bin/check --only web refuses');
  else if (services.length === 0) ok(r, 'docker; the test services are not running');
  else
    ok(
      r,
      `test services running (${services.join(', ')}), for every run here; stop them: (cd web && ${COMPOSE.join(' ')} down --volumes)`,
    );
}

async function locks(r: Report, run: Runner, git: Git): Promise<void> {
  r.lines.push('git');
  const common = (
    await git.out(['rev-parse', '--path-format=absolute', '--git-common-dir'])
  ).trim();
  const found = await run([
    'find',
    common,
    '-maxdepth',
    '3',
    '-name',
    '*.lock',
    '-not',
    '-path',
    '*/objects/*',
  ]);
  const lockFiles = found.stdout.split('\n').filter((l) => l !== '');
  const gitRunning = (await run(['pgrep', '-x', 'git'])).code === 0;
  if (lockFiles.length > 0 && !gitRunning)
    for (const l of lockFiles) fix(r, `stale git lock (no git running): rm ${l}`);
  else ok(r, 'no stale git locks');
}

interface PrHead {
  readonly state: string;
  readonly head: string;
}

/**
 * Output the tooling regenerates (cmake builds, bun install, the scripts' own logs). Anything else
 * untracked or ignored, tmp/notes.txt or a .env, is someone's work.
 */
const REGENERABLE =
  /^(build\/|node_modules\/|tmp\/lol\/|web\/(.+\/)?node_modules\/|web\/\.x\/)|\.tsbuildinfo$/;

/** Untracked, ignored or modified files outside build output: removing the worktree loses them. */
async function localFiles(run: Runner, tree: string): Promise<string[]> {
  const status = await run(
    ['git', 'status', '--porcelain', '--ignored', '--untracked-files=all', '-z'],
    {
      cwd: tree,
    },
  );
  if (status.code !== 0) return ['(git status failed)'];
  return status.stdout
    .split('\0')
    .filter((entry) => entry !== '')
    .map((entry) => entry.slice(3))
    .filter((path) => !REGENERABLE.test(path));
}

/** The first three of `files`, for a line. */
const someOf = (files: readonly string[]): string =>
  `${files.slice(0, 3).join(', ')}${files.length > 3 ? ', …' : ''}`;

/** Registrations whose directory is gone (git's own `prunable` mark in the listing). */
async function missingTrees(r: Report, git: Git, prune: boolean): Promise<void> {
  const missing = (await git.worktrees()).filter((w) => w.prunable === true);
  if (missing.length === 0) return;
  // Never plain `git worktree prune`: it forgets a detached HEAD that is the only ref to its
  // commits. --prune keeps each such HEAD as a ref first.
  fix(
    r,
    `worktrees whose directory is missing: bin/doctor --prune (keeps their unreferenced commits under refs/doctor/ first)\n${missing.map((w) => `      ${w.path}`).join('\n')}`,
  );
  if (!prune) return;
  const unknown = missing.filter((w) => w.head === undefined && w.branch === undefined);
  if (unknown.length > 0) {
    fix(r, `not pruning: cannot read the HEAD of ${unknown.map((w) => w.path).join(', ')}`);
    return;
  }
  for (const t of missing) {
    if (t.head === undefined) continue;
    if ((await git.out(['branch', '--all', '--contains', t.head])).trim() !== '') continue;
    const ref = `refs/doctor/${t.path.split('/').at(-1) ?? 'worktree'}-${t.head.slice(0, 9)}`;
    await git.out(['update-ref', ref, t.head]);
    note(r, `kept ${t.head.slice(0, 9)} of missing ${t.path} as ${ref}`);
  }
  await git.out(['worktree', 'prune']);
}

/** Every PR's state and head by branch, in one query; empty when gh cannot say. */
async function prHeads(run: Runner, cwd: string): Promise<Map<string, PrHead>> {
  const prs = new Map<string, PrHead>();
  if (Bun.which('gh') === null) return prs;
  const fields = 'headRefName,state,headRefOid,isCrossRepository';
  const list = await run(
    ['gh', 'pr', 'list', '--state', 'all', '--limit', '300', '--json', fields],
    { cwd },
  );
  if (list.code !== 0) return prs;
  for (const p of JSON.parse(list.stdout) as {
    headRefName: string;
    state: string;
    headRefOid: string;
    isCrossRepository: boolean;
  }[]) {
    // A fork's PR can share a branch name with ours: it says nothing about our branch.
    if (p.isCrossRepository || prs.has(p.headRefName)) continue;
    prs.set(p.headRefName, { state: p.state, head: p.headRefOid });
  }
  return prs;
}

async function worktrees(r: Report, run: Runner, git: Git, prune: boolean): Promise<void> {
  r.lines.push('worktrees');
  // origin/main is evidence only when this run fetched it: a stale one (offline, or main since
  // force-pushed) never authorizes deleting anything.
  // Only main is fetched, never pruned: a remote-tracking ref may be the last one to commits; a
  // deleted branch is told by the live listing below.
  const fresh = await git.ok([
    'fetch',
    '--quiet',
    'origin',
    '+refs/heads/main:refs/remotes/origin/main',
  ]);
  if (!fresh)
    note(r, 'git fetch origin failed: nothing is judged merged or deleted on its evidence');
  const main = await git.commonRoot();
  await missingTrees(r, git, prune);
  const prs = await prHeads(run, git.cwd);
  // A failed listing (offline) proves nothing: "gone" is inferred only from a good one.
  const listing = await run(['git', 'ls-remote', '--heads', 'origin'], { cwd: git.cwd });
  const remote =
    listing.code === 0
      ? new Set(listing.stdout.split('\n').map((l) => l.split('refs/heads/')[1] ?? ''))
      : undefined;
  if (remote === undefined) note(r, 'git ls-remote origin failed: no branch is judged gone');

  let stale = 0;
  for (const tree of await git.worktrees()) {
    if (tree.path === main) continue;
    const rel = relative(main, tree.path);
    if (!rel.startsWith('.claude/worktrees/')) {
      fix(
        r,
        `worktree ${tree.path} is outside .claude/worktrees (CLAUDE.md: one checkout): move or remove it`,
      );
      continue;
    }
    if (!existsSync(tree.path)) continue;
    const size = await du(run, tree.path);
    const branch = tree.branch;
    let why: string | undefined;
    // Pushed: it tracks its own name on origin (a branch made from origin/main tracks main).
    const merge =
      branch === undefined
        ? ''
        : (await run(['git', 'config', `branch.${branch}.merge`], { cwd: git.cwd })).stdout.trim();
    const pushed = branch !== undefined && merge === `refs/heads/${branch}`;
    const pr = branch === undefined ? undefined : prs.get(branch);
    const tip =
      branch === undefined
        ? (await run(['git', 'rev-parse', 'HEAD'], { cwd: tree.path })).stdout.trim()
        : (await git.out(['rev-parse', `refs/heads/${branch}`])).trim();
    const onMain = fresh && (await git.ok(['merge-base', '--is-ancestor', tip, 'origin/main']));
    if (branch === undefined) {
      // A detached worktree is never removed here: a commit made between this check and the
      // removal would lose its only ref. Reported, for a human to remove.
      if (onMain) {
        stale += 1;
        const local = await localFiles(run, tree.path);
        fix(
          r,
          local.length > 0
            ? `${rel} (${size}): a detached HEAD already on origin/main, but it holds files git would lose (${someOf(local)}): move them, then git worktree remove ${shq(rel)}`
            : `${rel} (${size}): a detached HEAD already on origin/main, nothing local: git worktree remove ${shq(rel)}`,
        );
      } else ok(r, `${rel} (${size}) on a detached HEAD with its own commits: in flight`);
      continue;
    } else if (
      pr !== undefined &&
      (pr.state === 'MERGED' || pr.state === 'CLOSED') &&
      pr.head === tip
    )
      // Only when the PR's head is this branch's tip: commits made after it are not covered.
      why = `${branch}'s PR is ${pr.state.toLowerCase()}`;
    else if (pushed && remote !== undefined && !remote.has(branch))
      why = `${branch} was pushed and is gone from origin`;
    else if (pushed && onMain) why = `${branch} is merged into origin/main`;
    if (why === undefined) {
      ok(r, `${rel} (${size}) on ${branch}: in flight`);
      continue;
    }
    stale += 1;
    if (!prune) {
      fix(r, `${rel} (${size}): ${why}: bin/doctor --prune`);
      continue;
    }
    const local = await localFiles(run, tree.path);
    if (local.length > 0) {
      fix(
        r,
        `${rel} (${size}): ${why}, but it holds files git would lose (${someOf(local)}): kept; commit, move or discard them first`,
      );
      continue;
    }
    r.say(`removing ${rel} (${size}, ${why})`);
    await git.out(['worktree', 'remove', tree.path]);
    // Only what is live decides: the exact head GitHub merged, or freshly fetched origin/main.
    const keptElsewhere = (pr?.state === 'MERGED' && tip === pr.head) || onMain;
    // Checked out in another worktree (at the same tip, even): that worktree owns it, keep it.
    const elsewhere = (await git.worktrees()).some((w) => w.branch === branch);
    // update-ref with the old value: deleted only if nobody moved the branch since it was checked.
    if (
      keptElsewhere &&
      !elsewhere &&
      (await git.ok(['update-ref', '-d', `refs/heads/${branch}`, tip]))
    ) {
      note(r, `removed ${rel} and its branch (${why})`);
    } else {
      note(
        r,
        `removed ${rel} (${why}); kept branch ${branch}: ${elsewhere ? 'another worktree has it checked out' : 'its tip is on no remote'} (git branch -D ${branch} when sure)`,
      );
    }
  }
  if (stale === 0) ok(r, 'no stale worktrees under .claude/worktrees');
}

async function disk(r: Report, run: Runner, roots: Roots, prune: boolean): Promise<void> {
  const root = roots.checkout;
  r.lines.push('disk');
  const tmp = join(root, 'tmp');
  if (existsSync(tmp)) ok(r, `tmp/: ${await du(run, tmp)}`);
  else ok(r, 'tmp/: empty');
  await scratchDir(r, run, root, prune);
  await testDirs(r, run, roots.temps);
  const fs = statfsSync(root);
  const freeGiB = Math.floor((fs.bavail * fs.bsize) / 2 ** 30);
  if (freeGiB < 10) fix(r, `only ${freeGiB} GiB free on this disk: a cold build needs about 10`);
  else ok(r, `${freeGiB} GiB free`);
}

/** Where it looks, and --prune deletes. All of them are given, none has a default: a test that
 * forgot one would clean the machine it runs on. */
export interface Roots {
  readonly checkout: string;
  /** Where killed tests leave their directories; only looked at. */
  readonly temps: readonly string[];
  readonly tidyCache: string;
  readonly vcpkgTrees: string;
}

export async function doctor(
  run: Runner,
  roots: Roots,
  prune: boolean,
  say: Report['say'],
): Promise<Report> {
  const root = roots.checkout;
  const git = new Git(run, root);
  // Side by side: most of them wait for a disk or for GitHub. The report keeps this order.
  const parts = await Promise.all(
    [
      async (r: Report) => {
        await toolchain(r, run);
        await linters(r, run);
        await testDir(r, run);
        await github(r, run);
      },
      (r: Report) => vcpkg(r, run, roots, prune),
      (r: Report) => ccache(r, run),
      (r: Report) => tidyCache(r, run, roots.tidyCache, prune),
      (r: Report) => builds(r, run, root),
      (r: Report) => web(r, run, root),
      async (r: Report) => {
        await locks(r, run, git); // before the fetch below, which takes some
        await worktrees(r, run, git, prune);
      },
      (r: Report) => disk(r, run, roots, prune),
    ].map(async (check) => {
      const r = report(say);
      await check(r);
      return r;
    }),
  );
  const all = report(say);
  for (const part of parts) {
    all.lines.push(...part.lines);
    all.fixes += part.fixes;
  }
  return all;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['prune']);
    onlyFlags(args, ['prune']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (args.positional.length > 0)
      throw usage(
        `bin/doctor: unexpected ${args.positional.join(' ')} (it takes no arguments; see -h)`,
      );
    const caches = process.env['XDG_CACHE_HOME'] ?? join(process.env['HOME'] ?? '', '.cache');
    const roots: Roots = {
      checkout: join(import.meta.dir, '..'),
      temps: [...new Set([TMPFS, tmpdir()])],
      tidyCache: cacheDir(),
      vcpkgTrees: join(caches, 'lol-vcpkg-installed'),
    };
    const found = await doctor(run, roots, flagBool(args, 'prune'), (text) =>
      process.stdout.write(`${text}\n`),
    );
    process.stdout.write(`${found.lines.join('\n')}\n`);
    if (found.fixes > 0) {
      process.stderr.write(`bin/doctor: ${found.fixes} thing(s) to fix (FIX lines)\n`);
      return EXIT.red;
    }
    process.stdout.write('bin/doctor: healthy\n');
    return EXIT.ok;
  });
}
