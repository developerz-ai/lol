// Regression for issue #127: the tidy leg must not fail because vcpkg was a blobless clone and
// configure was the first to ask github.com for the pinned baseline's versions/baseline.json.
// The helper under test is the shell function bin/lib.sh's vcpkg_bootstrap. We drive it with a fake
// `git` on PATH that models a partial clone whose baseline blob is only on the promisor remote. The
// OLD behaviour (check only <commit>^{commit}, clone --filter=blob:none, no local fetch) left the
// blob absent, so `git show <baseline>:versions/baseline.json` reached out and failed offline. The
// fix checks and materializes the blob, so the offline read succeeds. No network, no real git.
import { afterEach, expect, test } from 'bun:test';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const REPO_ROOT = join(import.meta.dir, '..');
const BASELINE = 'a'.repeat(40);
const LIB = join(REPO_ROOT, 'bin', 'lib.sh');

const dirs: string[] = [];
afterEach(() => {
  for (const d of dirs.splice(0)) rmSync(d, { recursive: true, force: true });
});

interface Model {
  /** Is the baseline blob materialized in the local object store on this run? */
  blobLocal: boolean;
  /** A partial clone marks promisor; the helper must clear it before fetching. */
  promisor: boolean;
  /** Simulate a github.com outage: a lazy promisor read cannot be served. */
  networkUp: boolean;
  /** False models a fresh clone: the helper must create it without a blobless filter. */
  warm: boolean;
  /** A fetch that "succeeds" without materializing the blob must still be retried. */
  fetchIsNoop?: boolean;
  /** Materialize the blob only from this fetch attempt on, so a loop that ignores verification fails. */
  materializeOnFetch?: number;
}

interface Result {
  readonly code: number;
  /** True while a partial-clone config key remains: configure could then fetch lazily. */
  readonly promise: boolean;
  readonly stdout: string;
  readonly stderr: string;
  readonly calls: string[];
  readonly root: string;
}

/**
 * A fake `git` as a bash script whose state lives in a file, so the fetch's mutation of the object
 * store survives across separate git processes. `cat-file -e <baseline>:versions/baseline.json`
 * succeeds only when the blob is local. `show` of the blob fails with a promisor timeout while it is
 * absent. Config state lives in a file too, so `--unset` really clears the promisor markers and a
 * test cannot pass on an unobserved unset. Every call is logged.
 */
function gitBin(model: Model): string {
  const dir = mkdtempSync(join(tmpdir(), 'lol-setup-git-'));
  dirs.push(dir);
  const stateFile = join(dir, 'state');
  const callsFile = join(dir, 'calls');
  const configFile = join(dir, 'config');
  writeFileSync(stateFile, `${model.blobLocal ? 1 : 0}\n`);
  if (model.warm) {
    mkdirSync(join(dir, 'vcpkg', '.git'), { recursive: true });
    writeFileSync(join(dir, 'vcpkg', 'bootstrap-vcpkg.sh'), '');
  }
  writeFileSync(
    configFile,
    model.promisor
      ? 'extensions.partialClone=origin\nremote.origin.promisor=true\nremote.origin.partialclonefilter=blob:none\n'
      : '',
  );
  // `sleep` is part of the retry backoff; make it instant so an outage test never waits 15 s.
  writeFileSync(join(dir, 'sleep'), '#!/usr/bin/env bash\nexit 0\n', { mode: 0o755 });
  writeFileSync(
    join(dir, 'git'),
    `#!/usr/bin/env bash
printf '%s\\n' "$*" >> "${callsFile}"
state() { cat "${stateFile}"; }
# git -C <path> <subcommand>: skip the global -C option to find the subcommand.
cmd=$1
[[ $cmd == -C ]] && cmd=$3
case "$cmd" in
  clone)
    root=\${@: -1}
    mkdir -p "$root/.git"
    : > "$root/bootstrap-vcpkg.sh"
    exit 0
    ;;
  config)
    found=0
    for arg in "$@"; do [[ $arg == --unset ]] && found=1; done
    key=none
    [[ "$*" == *extensions.partialClone* ]] && key=extensions.partialClone
    [[ "$*" == *remote.origin.promisor* ]] && key=remote.origin.promisor
    [[ "$*" == *remote.origin.partialclonefilter* ]] && key=remote.origin.partialclonefilter
    if [[ $found -eq 1 ]]; then
      grep -v "^$key=" "${configFile}" > "${configFile}.new"
      mv "${configFile}.new" "${configFile}"
      exit 0
    fi
    grep -q "^$key=" "${configFile}"
    exit $?
    ;;
  cat-file)
    if [[ "$*" == *":versions/baseline.json" ]]; then
      [[ $(state) == 1 ]] && exit 0 || exit 1
    fi
    exit 0
    ;;
  fetch)
    # A non-shallow fetch is the old behaviour: it can be refused or slow on a large vcpkg
    # history. Grade the flags, not just that a fetch was attempted.
    [[ "$*" == *"--depth 1 origin $BASELINE"* ]] || exit 2
    if [[ ${model.networkUp} == true ]]; then
      attempts=$(( $(cat "${join(dir, 'fetches')}" 2>/dev/null || echo 0) + 1 ))
      echo "$attempts" > "${join(dir, 'fetches')}"
      if [[ ${model.fetchIsNoop} != true ]]; then
        threshold=${model.materializeOnFetch ?? 1}
        if [[ $attempts -ge $threshold ]]; then
          echo 1 > "${stateFile}"
        fi
      fi
      exit 0
    fi
    exit 128
    ;;
  show)
    if [[ $(state) == 1 ]]; then echo '{"default":"x"}'; exit 0; fi
    echo "fatal: could not fetch from promisor remote: SSL connection timeout" >&2
    exit 128
    ;;
  *) exit 0 ;;
esac
`,
    { mode: 0o755 },
  );
  return dir;
}

/** Run vcpkg_bootstrap with the fake git, then the offline blob read configure performs. */
function provision(model: Model): Result {
  const bin = gitBin(model);
  const root = join(bin, 'vcpkg');
  const path = `${bin}:${process.env['PATH'] ?? ''}`;
  const cmd = `source "${LIB}" && vcpkg_bootstrap "${root}" "${BASELINE}" "file://fake/vcpkg"`;
  const sh = Bun.spawnSync(['bash', '-c', cmd], {
    cwd: REPO_ROOT,
    env: { ...process.env, PATH: path },
  });
  // No origin remote and no network: a lazy promisor read cannot be served.
  const read = Bun.spawnSync(['git', '-C', root, 'show', `${BASELINE}:versions/baseline.json`], {
    cwd: REPO_ROOT,
    env: { ...process.env, PATH: path },
  });
  const callsFile = join(bin, 'calls');
  const logged = existsSync(callsFile) ? readFileSync(callsFile, 'utf8') : '';
  // What configure would see: a remaining promisor marker means a later blob read fetches lazily.
  const config = readFileSync(join(bin, 'config'), 'utf8');
  const calls = logged
    .trim()
    .split('\n')
    .filter((l) => l !== '');
  return {
    // Bun types exitCode as number | null; a signal-killed process has no code, grade it red.
    code: sh.exitCode ?? 1,
    promise: config.includes('='),
    stdout: read.stdout.toString(),
    stderr: sh.stderr.toString() + read.stderr.toString(),
    calls,
    root,
  };
}

test('a github.com outage with no local blob fails, but never clones blobless', () => {
  const r = provision({ blobLocal: false, promisor: true, networkUp: false, warm: false });
  expect(r.code).not.toBe(0);
  expect(r.stdout).not.toContain('"default"');
  // An old setup that only checked <baseline>^{commit} exited 0 here, and configure then spent
  // 302 s on the promisor fetch before failing. The helper itself must refuse this checkout.
  expect(r.stderr).toContain('could not fetch vcpkg baseline');
  expect(r.stderr).toContain('after 3 tries');
  expect(r.stderr).toContain('SSL connection timeout'); // the offline read configure performs
  // The one clone is shallow and unfiltered: a blobless clone is the defect this replaces.
  const clones = r.calls.filter((c) => c.startsWith('clone'));
  expect(clones).toHaveLength(1);
  expect(clones[0]).toContain('--depth 1');
  expect(clones[0]).not.toContain('--filter');
});

test('with github.com down, a fetched baseline blob is readable offline', () => {
  const r = provision({ blobLocal: false, promisor: true, networkUp: true, warm: true });
  expect(r.code).toBe(0);
  expect(r.stdout).toContain('"default"');
  const joined = r.calls.join('\n');
  expect(joined).toContain('fetch');
  // This case uses a warm checkout, so no clone happens at all; the fresh-clone case above
  // asserts the clone flags directly instead.
  expect(r.calls.some((c) => c.startsWith('clone'))).toBe(false);
  // The pinned baseline is fetched shallowly, and the promisor flag is cleared so no later read is
  // silently lazily fetched.
  expect(
    r.calls.some((c) => c.includes('fetch') && c.includes(BASELINE) && c.includes('--depth 1')),
  ).toBe(true);
  // Git's marker is extensions.partialClone; clearing only the remote keys leaves lazy fetch on.
  expect(r.calls.some((c) => c.includes('config --unset extensions.partialClone'))).toBe(true);
  expect(r.calls.some((c) => c.includes('config --unset remote.origin.promisor'))).toBe(true);
  expect(r.calls.some((c) => c.includes('config --unset remote.origin.partialclonefilter'))).toBe(
    true,
  );
  expect(r.promise).toBe(false);
  // Every git command, including the clone check and the fetch, must target the pinned root.
  expect(r.calls.every((c) => c.includes(`-C ${r.root}`) || c.startsWith('clone'))).toBe(true);
  // Markers must be cleared before the fetch: otherwise it completes a promisor clone lazily.
  const fetches = r.calls.findIndex((c) => c.includes(' fetch '));
  const unsets = r.calls.findIndex((c) => c.includes('config --unset extensions.partialClone'));
  expect(fetches).toBeGreaterThan(unsets);
});

test('a warm checkout with the blob local needs no fetch at all', () => {
  const r = provision({ blobLocal: true, promisor: false, networkUp: false, warm: true });
  expect(r.code).toBe(0);
  expect(r.stdout).toContain('"default"');
  // A fetch that cannot materialize the blob (the network is down here) would turn this case red.
  expect(r.calls.some((c) => c.includes(' fetch '))).toBe(false);
});

test('a fetch that leaves the blob absent is retried, then refused', () => {
  const r = provision({
    blobLocal: false,
    promisor: false,
    networkUp: true,
    warm: true,
    fetchIsNoop: true,
  });
  expect(r.code).not.toBe(0);
  expect(r.stdout).not.toContain('"default"');
  expect(r.stderr).toContain('could not fetch vcpkg baseline');
  // A "successful" fetch that did not materialize the blob must not end the retry loop early.
  expect(r.calls.filter((c) => c.includes(' fetch '))).toHaveLength(3);
});

test('a fetch that materializes the blob on the third try stops there', () => {
  // A loop that breaks on `fetch` exit status alone stops after try 1 and fails the final blob
  // check. A loop that retries without verifying after each fetch never finds the blob and fails.
  const r = provision({
    blobLocal: false,
    promisor: false,
    networkUp: true,
    warm: true,
    materializeOnFetch: 3,
  });
  expect(r.code).toBe(0);
  expect(r.stdout).toContain('"default"');
  expect(r.calls.filter((c) => c.includes(' fetch '))).toHaveLength(3);
});
