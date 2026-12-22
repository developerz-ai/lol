// bin/doctor [--prune]: is this checkout and box fit to build lol? Run it after a reboot, a
// toolchain upgrade, or when a build fails for no reason in the diff. Read-only unless --prune.

import {
  existsSync,
  lstatSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  renameSync,
  rmSync,
  statfsSync,
  statSync,
} from 'node:fs';
import { basename, dirname, join, relative } from 'node:path';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import { BUILD_LOCK, DEPS_RECORD, dependencySet } from './lib/cmake';
import { type Runner, run } from './lib/exec';
import { EXIT, main, ScriptExit, usage } from './lib/exit';
import { Git } from './lib/git';
import { LLVM_MAJOR, llvmTool } from './lib/llvm';
import { tryLock } from './lib/lock';
import { pruneRuns } from './lib/log';
import { shq } from './lib/terminal';
import { cacheDir, KEEP_MS, TidyCache } from './lib/tidy-cache';
import { pickCxx, vcpkgRoot } from './lib/toolchain';

export const HELP = `Usage: bin/doctor [--prune]

Checks: the toolchain (a C++23 compiler, cmake, ninja, bun, clang-format and clang-tidy of CI's
LLVM major; optional ccache, mold, gh, heavy); vcpkg (its root, the manifest's baseline, the
binary cache, the shared vcpkg_installed trees); ccache (a full one evicts what the next build
needs) and bin/tidy's cache of clean results; build dirs whose toolchain file or compiler is gone
(a cleared /tmp, an upgrade), that no preset makes, or that belong to a seat (LOL_SEAT:
build/<preset>@<seat>; also build/ag-*) and were not built in for 2 days; git locks left by a
killed git; .claude/worktrees whose PR merged or closed, whose pushed branch is gone from origin, or
that landed on origin/main; disk use under tmp/ and free space.
  --prune   remove what it lists as stale:
            worktrees: a clean one only (a dirty one is named and kept), and its branch only when
            the tip is kept elsewhere (origin/main, a remote branch, or the exact head GitHub
            merged); otherwise the branch stays
            a seat's idle build dir, with its logs of a day ago and older, unless a run holds it
            clang-tidy results unused for 14 days

Exit codes: 0 healthy · 1 something to fix (each FIX line names it) · 75 git is missing`;

const DAY_MS = 86_400_000;

export interface Report {
  readonly lines: string[];
  fixes: number;
}

const ok = (r: Report, text: string): void => void r.lines.push(`  ok    ${text}`);
const note = (r: Report, text: string): void => void r.lines.push(`  note  ${text}`);
const fix = (r: Report, text: string): void => {
  r.lines.push(`  FIX   ${text}`);
  r.fixes += 1;
};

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
  for (const tool of ['cmake', 'ninja', 'bun']) {
    if (Bun.which(tool) === null) fix(r, `missing ${tool}: run bin/setup`);
    else ok(r, tool);
  }
  for (const tool of ['ccache', 'mold', 'gh', 'heavy']) {
    if (Bun.which(tool) === null) note(r, `optional ${tool} not found`);
    else ok(r, tool);
  }
}

/**
 * clang-format and clang-tidy of CI's LLVM major (scripts/lib/llvm.ts): another major formats and
 * lints differently, so bin/check refuses it; doctor says so instead of calling it ok.
 */
export async function linters(
  r: Report,
  run: Runner,
  which: (name: string) => string | null = (name) => Bun.which(name),
): Promise<void> {
  for (const tool of ['clang-format', 'clang-tidy'] as const) {
    const found = await llvmTool(run, 'bin/doctor', tool, which).then(
      () => true,
      (error: unknown) => {
        if (error instanceof ScriptExit) return false;
        throw error;
      },
    );
    if (found) ok(r, `${tool} ${LLVM_MAJOR}`);
    else
      fix(
        r,
        `no ${tool} ${LLVM_MAJOR} (CI's major; bin/check refuses another): sudo apt-get install -y ${tool}-${LLVM_MAJOR}`,
      );
  }
}

async function vcpkg(r: Report, run: Runner, root: string): Promise<void> {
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
  const shared = join(cache, 'lol-vcpkg-installed');
  if (existsSync(shared)) {
    ok(
      r,
      `shared vcpkg_installed trees: ${readdirSync(shared).length}, ${await du(run, shared)} (one per dependency set; delete an old one freely)`,
    );
  }
}

const GIB_IN_KIB = 1024 * 1024;

export async function ccache(
  r: Report,
  run: Runner,
  which: (name: string) => string | null = (name) => Bun.which(name),
): Promise<void> {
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
  const { kept, stale } = new TidyCache(dir).prune(KEEP_MS, prune);
  ok(r, `${dir}: ${prune ? kept : kept + stale} clean results, ${await du(run, dir)}`);
  if (stale === 0) return;
  const what = `${stale} unused for ${KEEP_MS / DAY_MS} days`;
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

/** A seat's build dir with nothing built in it for this long belongs to an agent that is gone. */
const SEAT_IDLE_MS = 2 * DAY_MS;

/** The seat of build/<preset>@<seat> (LOL_SEAT), or of an older build/ag-<seat>. */
function seatOf(name: string, presets: ReadonlySet<string | undefined>): string | undefined {
  const old = /^ag-(.+)$/.exec(name)?.[1];
  if (old !== undefined) return old;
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

/** A seat's build dir: gigabytes that only its agent uses. True when it was removed. */
function seatDir(
  r: Report,
  dir: string,
  shown: string,
  prune: boolean,
  remove: (path: string) => void,
): boolean {
  const idle = Date.now() - lastUse(dir);
  if (idle < SEAT_IDLE_MS) {
    ok(r, `${shown}: a seat's, last used ${Math.floor(idle / 3_600_000)} h ago`);
    return false;
  }
  const why = `a seat's, not used for ${Math.floor(idle / DAY_MS)} days`;
  if (!prune) {
    fix(r, `${shown}: ${why}: bin/doctor --prune`);
    return false;
  }
  using lock = tryLock(join(dir, BUILD_LOCK));
  if (lock === undefined) {
    ok(r, `${shown}: ${why}, but a run holds it: in use`);
    return false;
  }
  // Moved first, into a directory made here: a run that starts now gets a new one, not one that is
  // being emptied, and nothing but the seat's is deleted. A killed prune leaves it to be named.
  const removing = mkdtempSync(join(dirname(dir), 'doctor-removing-'));
  renameSync(dir, join(removing, basename(dir)));
  remove(removing);
  note(r, `removed ${shown}: ${why}`);
  return true;
}

const removeTree = (path: string): void => rmSync(path, { recursive: true, force: true });

/** `remove`: how a pruned build dir is deleted; a test's own cuts it short. */
export async function builds(
  r: Report,
  run: Runner,
  root: string,
  prune = false,
  remove = removeTree,
): Promise<void> {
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
  if (!existsSync(buildDir)) return;
  for (const name of readdirSync(buildDir)) {
    if (name === 'vcpkg_installed') continue;
    const dir = join(buildDir, name);
    const size = await du(run, dir);
    // By its name and by what every build dir has: a run's lock, or in an older one CMake's cache.
    const built = [BUILD_LOCK, 'CMakeCache.txt'].some((file) => existsSync(join(dir, file)));
    const seat = built && lstatSync(dir).isDirectory() ? seatOf(name, presets) : undefined;
    if (seat !== undefined) {
      const removed = seatDir(r, dir, `build/${name} (${size})`, prune, remove);
      const others = readdirSync(buildDir).some((n) => n.endsWith(`@${seat}`));
      if (removed && !others)
        // Old runs only: a scoped bin/check with no C++ holds no build dir, and may be running.
        for (const script of ['check', 'test'])
          pruneRuns(join(root, 'tmp/lol', `${script}@${seat}`));
      continue;
    }
    if (!presets.has(name) && !SCRIPT_BUILD_DIRS.includes(name)) {
      fix(r, `build/${name} (${size}) is not a preset's build dir: rm -rf build/${name}`);
      continue;
    }
    const cachePath = join(dir, 'CMakeCache.txt');
    if (!existsSync(cachePath)) {
      note(r, `build/${name} (${size}) was never configured: cmake --preset ${name}`);
      continue;
    }
    const cache = readFileSync(cachePath, 'utf8');
    const gone = ['CMAKE_TOOLCHAIN_FILE', 'CMAKE_CXX_COMPILER'].flatMap((key) => {
      const value = new RegExp(`^${key}:[A-Z]*=(.*)$`, 'm').exec(cache)?.[1];
      return value !== undefined && value !== '' && !existsSync(value)
        ? [`${key} (${value}) is gone`]
        : [];
    });
    const days = Math.floor((Date.now() - statSync(cachePath).mtimeMs) / DAY_MS);
    const age = days > 0 ? `, configured ${days} day(s) ago` : '';
    const recordPath = join(dir, DEPS_RECORD);
    const recorded = existsSync(recordPath) ? readFileSync(recordPath, 'utf8').trim() : undefined;
    if (gone.length > 0)
      fix(r, `build/${name}: ${gone.join('; ')}: rm -rf build/${name} && cmake --preset ${name}`);
    else if (recorded !== undefined && recorded !== dependencySet(root))
      note(
        r,
        `build/${name} (${size}${age}) was configured for another dependency set: the next bin/test or bin/check reconfigures it from scratch`,
      );
    else ok(r, `build/${name} (${size}${age})`);
  }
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
const REGENERABLE = /^(build\/|node_modules\/|tmp\/lol\/)/;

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
  // Registrations whose directory is gone (git's own `prunable` mark in the listing).
  const missing = (await git.worktrees()).filter((w) => w.prunable === true);
  if (missing.length > 0) {
    // Never plain `git worktree prune`: it forgets a detached HEAD that is the only ref to its
    // commits. --prune keeps each such HEAD as a ref first.
    fix(
      r,
      `worktrees whose directory is missing: bin/doctor --prune (keeps their unreferenced commits under refs/doctor/ first)\n${missing.map((w) => `      ${w.path}`).join('\n')}`,
    );
    const unknown = missing.filter((w) => w.head === undefined && w.branch === undefined);
    if (prune && unknown.length > 0)
      fix(r, `not pruning: cannot read the HEAD of ${unknown.map((w) => w.path).join(', ')}`);
    else if (prune) {
      // A registration may hold the only ref to a detached HEAD's commits: keep each such HEAD
      // under refs/doctor/ before git forgets it.
      for (const t of missing) {
        if (t.head === undefined) continue;
        if ((await git.out(['branch', '--all', '--contains', t.head])).trim() !== '') continue;
        const ref = `refs/doctor/${t.path.split('/').at(-1) ?? 'worktree'}-${t.head.slice(0, 9)}`;
        await git.out(['update-ref', ref, t.head]);
        note(r, `kept ${t.head.slice(0, 9)} of missing ${t.path} as ${ref}`);
      }
      await git.out(['worktree', 'prune']);
    }
  }
  // One query each: every PR's state and head by branch, and origin's branches.
  const prs = new Map<string, PrHead>();
  if (Bun.which('gh') !== null && (await run(['gh', 'auth', 'status'])).code === 0) {
    const list = await run(
      [
        'gh',
        'pr',
        'list',
        '--state',
        'all',
        '--limit',
        '300',
        '--json',
        'headRefName,state,headRefOid,isCrossRepository',
      ],
      { cwd: git.cwd },
    );
    if (list.code === 0) {
      for (const p of JSON.parse(list.stdout) as {
        headRefName: string;
        state: string;
        headRefOid: string;
        isCrossRepository: boolean;
      }[]) {
        // A fork's PR can share a branch name with ours: it says nothing about our branch.
        if (p.isCrossRepository) continue;
        if (!prs.has(p.headRefName)) prs.set(p.headRefName, { state: p.state, head: p.headRefOid });
      }
    }
  }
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
            ? `${rel} (${size}): a detached HEAD already on origin/main, but it holds files git would lose (${local.slice(0, 3).join(', ')}${local.length > 3 ? ', …' : ''}): move them, then git worktree remove ${shq(rel)}`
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
        `${rel} (${size}): ${why}, but it holds files git would lose (${local.slice(0, 3).join(', ')}${local.length > 3 ? ', …' : ''}): kept; commit, move or discard them first`,
      );
      continue;
    }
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

async function disk(r: Report, run: Runner, root: string): Promise<void> {
  r.lines.push('disk');
  const tmp = join(root, 'tmp');
  if (existsSync(tmp)) ok(r, `tmp/: ${await du(run, tmp)}`);
  else ok(r, 'tmp/: empty');
  const fs = statfsSync(root);
  const freeGiB = Math.floor((fs.bavail * fs.bsize) / 2 ** 30);
  if (freeGiB < 10) fix(r, `only ${freeGiB} GiB free on this disk: a cold build needs about 10`);
  else ok(r, `${freeGiB} GiB free`);
}

export async function doctor(run: Runner, root: string, prune: boolean): Promise<Report> {
  const r: Report = { lines: [], fixes: 0 };
  const git = new Git(run, root);
  await toolchain(r, run);
  await linters(r, run);
  await vcpkg(r, run, root);
  await ccache(r, run);
  await tidyCache(r, run, cacheDir(), prune);
  await builds(r, run, root, prune);
  await locks(r, run, git);
  await worktrees(r, run, git, prune);
  await disk(r, run, root);
  return r;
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
    const report = await doctor(run, join(import.meta.dir, '..'), flagBool(args, 'prune'));
    process.stdout.write(`${report.lines.join('\n')}\n`);
    if (report.fixes > 0) {
      process.stderr.write(`bin/doctor: ${report.fixes} thing(s) to fix (FIX lines)\n`);
      return EXIT.red;
    }
    process.stdout.write('bin/doctor: healthy\n');
    return EXIT.ok;
  });
}
