import { afterEach, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { ciFailures, type Deps, reproFor } from './ci-failures';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';

const fixture = (name: string): string =>
  readFileSync(join(import.meta.dir, 'fixtures/ci-failures', name), 'utf8');

interface Job {
  id: string;
  name: string;
  conclusion: string;
  steps?: number;
  failedSteps?: number;
  log: string;
}

/** A PR whose head has one ci run; `after` is what its jobs look like once the run ended. */
const world = (jobs: Job[], status = 'completed', after?: Job[], repo?: string) => {
  const state = { status, jobs, logReads: 0, watched: 0, reruns: [] as string[] };
  const fake = fakeRunner((argv) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh pr view 7'))
      return {
        stdout: JSON.stringify({
          number: 7,
          url: 'u',
          headRefOid: 'a'.repeat(40),
          headRefName: 'feat/x',
          baseRefName: 'main',
          state: 'OPEN',
          mergeable: 'MERGEABLE',
        }),
      };
    if (cmd.includes('actions/runs?head_sha='))
      return {
        stdout: [
          { id: '40', workflow: 'ci', status: 'completed', conclusion: 'failure' },
          { id: '41', workflow: 'ci', status: state.status, conclusion: '' },
          { id: '39', workflow: 'pages', status: 'completed', conclusion: 'success' },
        ]
          .map((r) => JSON.stringify(r))
          .join('\n'),
      };
    if (cmd.startsWith('gh api repos/{owner}/{repo}/actions/runs/41 '))
      return {
        stdout: JSON.stringify({ id: '41', workflow: 'ci', status: state.status, conclusion: '' }),
      };
    if (cmd.includes('actions/runs/39/jobs')) return { stdout: '' };
    if (cmd.includes('actions/runs/41/jobs'))
      return {
        stdout: state.jobs
          .map((j) =>
            JSON.stringify({
              id: j.id,
              name: j.name,
              status: 'completed',
              conclusion: j.conclusion,
              steps: j.steps ?? 20,
              failedSteps: j.failedSteps ?? (j.conclusion === 'failure' ? 1 : 0),
            }),
          )
          .join('\n'),
      };
    const log = /actions\/jobs\/(\d+)\/logs/.exec(cmd)?.[1];
    if (log !== undefined) {
      state.logReads += 1;
      return { stdout: state.jobs.find((j) => j.id === log)?.log ?? '' };
    }
    if (cmd.startsWith('gh run watch 41')) {
      state.watched += 1;
      state.status = 'completed';
      if (after !== undefined) state.jobs = after;
      return { stdout: 'run 41 completed\n' };
    }
    if (cmd.startsWith('gh run rerun')) {
      state.reruns.push(argv[3] ?? '');
      return {};
    }
    return undefined;
  });
  const dir = mkdtempSync(join(tmpdir(), 'ci-failures-test-'));
  dirs.push(dir);
  const out: string[] = [];
  const calls: string[] = [];
  const deps: Deps = {
    // With a repo, every call is recorded and answered as the same world.
    gh: new Gh(
      async (argv, o) => {
        calls.push(argv.join(' '));
        return fake.run(
          argv.map((a) =>
            repo === undefined ? a : a.replace(`repos/${repo}/`, 'repos/{owner}/{repo}/'),
          ),
          o,
        );
      },
      '.',
      undefined,
      repo,
    ),
    dir,
    root: dir,
    legs: ['gcc-14', 'clang-19', 'tsan', 'tidy-1', 'tidy-2', 'tidy-3', 'tidy-4'],
    write: (t) => out.push(t),
  };
  return { deps, state, out, calls, text: () => out.join('') };
};

const dirs: string[] = [];
afterEach(() => {
  for (const d of dirs.splice(0)) rmSync(d, { recursive: true, force: true });
});

const plain = { json: false, rerunInfra: false };
const tsan: Job = {
  id: '101',
  name: 'bin/check (tsan)',
  conclusion: 'failure',
  log: fixture('tsan.log'),
};
const network: Job = {
  id: '102',
  name: 'bin/check (tidy-3)',
  conclusion: 'failure',
  log: fixture('setup-network.log'),
};
const cancelled: Job = {
  id: '103',
  name: 'bin/check (tidy-1)',
  conclusion: 'cancelled',
  log: fixture('cancelled.log'),
};
const aggregate: Job = { id: '104', name: 'check', conclusion: 'failure', log: 'exit 1\n' };

test('the local repro of a job: its bin/ci leg, or none', () => {
  const legs = ['gcc-14', 'tidy-2'];
  expect(reproFor('bin/check (tidy-2)', legs, 7)).toBe('bin/ci tidy-2');
  expect(reproFor('bin/check (msvc)', legs, 7)).toBe('');
  expect(reproFor('revert-guard', legs, 7)).toBe('bin/ci revert-guard 7');
  expect(reproFor('public-tree', legs, 7)).toBe('bin/ci public-tree');
  expect(reproFor('check', legs, 7)).toBe('');
});

test("a code failure: the newest run's jobs, stage, cause, class and repro; exit 1", async () => {
  const w = world([tsan, network, aggregate]);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  const text = w.text();
  expect(text).toContain('bin/check (tsan) (ci) · code · repro: bin/ci tsan\n');
  expect(text).toContain('  bin/check: tsan tests is red after 110s');
  expect(text).toContain('  WARNING: ThreadSanitizer: data race (pid=7302)\n');
  expect(text).toContain('  log: 41/101.log\n');
  expect(text).toContain(
    "bin/check (tidy-3) (ci) · infra (fatal: unable to access 'https://github.com/microsoft/vcpkg/': SSL connection timeout) · repro: bin/ci tidy-3\n",
  );
  // The aggregate check only repeats the legs' verdict.
  expect(text).not.toContain('check (ci) ·');
  expect(w.out.at(-1)).toBe(
    'bin/ci-failures: #7 at aaaaaaaaa: 2 failed job(s): 1 code, 0 setup, 1 infra\n',
  );
  // The log is clean on disk and downloaded once: a second look reads the file.
  const saved = readFileSync(join(w.deps.dir, '41', '101.log'), 'utf8');
  expect(saved).not.toContain(String.fromCharCode(27));
  expect(saved).not.toMatch(/^\d{4}-\d\d-\d\dT/m);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  // Two logs (the aggregate's is never read), each once.
  expect(w.state.logReads).toBe(2);
});

test('infra only is exit 3; nothing failed is 0', async () => {
  expect(await ciFailures(world([network, cancelled]).deps, { pr: 7 }, plain)).toBe(3);
  expect(await ciFailures(world([]).deps, { pr: 7 }, plain)).toBe(0);
});

test('--json: one object per failed job', async () => {
  const w = world([network]);
  expect(await ciFailures(w.deps, { run: '41' }, { json: true, rerunInfra: false })).toBe(3);
  const [job] = JSON.parse(w.text()) as Record<string, unknown>[];
  expect(job).toMatchObject({
    run: '41',
    workflow: 'ci',
    job: '102',
    name: 'bin/check (tidy-3)',
    class: 'infra',
    repro: 'bin/ci tidy-3',
    log: '41/102.log',
  });
});

test('--rerun-infra refuses when a job is code, and re-runs nothing', async () => {
  const w = world([tsan, network]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(1);
  expect(w.out.at(-1)).toContain('--rerun-infra refused: bin/check (tsan) is code');
  expect(w.state.reruns).toEqual([]);
});

test('--rerun-infra waits for a running run with gh run watch, then re-runs its failed jobs', async () => {
  const w = world([cancelled], 'in_progress');
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(3);
  expect(w.state.watched).toBe(1);
  expect(w.state.reruns).toEqual(['41']);
  expect(w.out.at(-1)).toContain('re-run started');
});

test('--rerun-infra: a job that failed for real while it waited stops the re-run', async () => {
  const w = world([cancelled], 'in_progress', [cancelled, tsan]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(1);
  expect(w.text()).toContain('run 41 ended with bin/check (tsan) code: no re-run');
  expect(w.state.reruns).toEqual([]);
});

test('--repo: the PR, the runs, the logs, the watch and the re-run are all that repo', async () => {
  const w = world([cancelled], 'in_progress', undefined, 'acme/app');
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(3);
  const gh = w.calls.filter((c) => c.startsWith('gh '));
  expect(gh.filter((c) => c.startsWith('gh pr ') || c.startsWith('gh run ')).length).toBe(3);
  for (const c of gh) {
    if (c.startsWith('gh pr ') || c.startsWith('gh run '))
      expect(c.endsWith(' --repo acme/app')).toBe(true);
    else expect(c).toContain('repos/acme/app/');
  }
});
