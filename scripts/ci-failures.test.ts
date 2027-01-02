import { afterEach, expect, test } from 'bun:test';
import { mkdtempSync, readdirSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { ciFailures, claimSave, type Deps, reproFor } from './ci-failures';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';

const fixture = (name: string): string =>
  readFileSync(join(import.meta.dir, 'fixtures/ci-failures', name), 'utf8');

interface Job {
  id: string;
  name: string;
  conclusion: string;
  steps?: { name: string; conclusion: string }[];
  /** undefined: GitHub fails the log read (HTTP 502). */
  log?: string | undefined;
}

/**
 * A PR whose head has one ci run (41, attempt 1) and a passing pages run. `attempt2`: the jobs of
 * a re-run someone started after this command read the run, which must never be read.
 */
const world = (
  jobs: Job[],
  options: { status?: string; attempt2?: Job[]; repo?: string; oldGh?: boolean } = {},
) => {
  const state = { logReads: 0, jobReads: [] as string[] };
  const ci = '.github/workflows/ci.yml';
  const runs = [
    { id: '40', workflowId: '1', workflow: 'ci', path: ci, attempt: 1, status: 'completed' },
    {
      id: '41',
      workflowId: '1',
      workflow: 'ci',
      path: ci,
      attempt: 1,
      status: options.status ?? 'completed',
    },
    {
      id: '39',
      workflowId: '3',
      workflow: 'pages',
      path: 'p.yml',
      attempt: 1,
      status: 'completed',
    },
  ];
  const jobLines = (list: Job[]) =>
    list
      .map((j) =>
        JSON.stringify({
          id: j.id,
          name: j.name,
          status: 'completed',
          conclusion: j.conclusion,
          steps:
            j.steps ??
            (j.conclusion === 'failure' ? [{ name: 'Run bin/check', conclusion: 'failure' }] : []),
        }),
      )
      .join('\n');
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
      return { stdout: runs.map((r) => JSON.stringify(r)).join('\n') };
    if (cmd.startsWith('gh api repos/{owner}/{repo}/actions/runs/41 '))
      return { stdout: JSON.stringify(runs[1]) };
    const jobsOf = /actions\/runs\/(\d+)\/attempts\/(\d+)\/jobs/.exec(cmd);
    if (jobsOf !== null) {
      state.jobReads.push(`${jobsOf[1]}/${jobsOf[2]}`);
      if (jobsOf[1] !== '41') return { stdout: '' };
      return { stdout: jobLines(jobsOf[2] === '2' ? (options.attempt2 ?? []) : jobs) };
    }
    const log = /actions\/jobs\/(\d+)\/logs/.exec(cmd)?.[1];
    if (log !== undefined) {
      if (options.oldGh === true && cmd.includes('--allow-escape-sequences'))
        return { code: 1, stderr: 'unknown flag: --allow-escape-sequences\n\nUsage:  gh api …\n' };
      state.logReads += 1;
      const job = [...jobs, ...(options.attempt2 ?? [])].find((j) => j.id === log);
      if (job?.log === undefined) return { code: 1, stderr: 'HTTP 502: Bad Gateway' };
      return { stdout: job.log };
    }
    return undefined;
  });
  const out: string[] = [];
  const notes: string[] = [];
  const calls: string[] = [];
  const repo = options.repo;
  const deps: Deps = {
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
    legs: ['gcc-14', 'clang-19', 'tsan', 'tidy-1', 'tidy-2', 'tidy-3', 'tidy-4'],
    write: (t) => out.push(t),
    note: (t) => notes.push(t),
  };
  return { deps, state, out, notes, calls, text: () => out.join('') };
};

const dirs: string[] = [];
afterEach(() => {
  for (const d of dirs.splice(0)) rmSync(d, { recursive: true, force: true });
});
const fresh = (): string => {
  const d = mkdtempSync(join(tmpdir(), 'ci-failures-test-'));
  dirs.push(d);
  return d;
};

const plain = { json: false };
const tsan: Job = {
  id: '101',
  name: 'bin/check (tsan)',
  conclusion: 'failure',
  log: fixture('tsan.log'),
};
const setup: Job = {
  id: '102',
  name: 'bin/check (tidy-3)',
  conclusion: 'failure',
  steps: [{ name: 'Run bin/setup', conclusion: 'failure' }],
  log: fixture('setup-network.log'),
};
const cancelled: Job = {
  id: '103',
  name: 'bin/check (tidy-1)',
  conclusion: 'cancelled',
  steps: [{ name: 'Run bin/check --only tidy', conclusion: 'cancelled' }],
  log: fixture('cancelled.log'),
};
const timedOut: Job = {
  id: '104',
  name: 'bin/check (gcc-14)',
  conclusion: 'timed_out',
  steps: [{ name: 'Run bin/check --only asan', conclusion: 'cancelled' }],
  log: '2026-12-18T21:40:01.0000000Z [120/399] Building CXX object x.o\n',
};

test('the local repro of a job: its bin/ci leg, or none', () => {
  const legs = ['gcc-14', 'tidy-2'];
  expect(reproFor('bin/check (tidy-2)', legs, 7)).toBe('bin/ci tidy-2');
  expect(reproFor('bin/check (msvc)', legs, 7)).toBe('');
  expect(reproFor('revert-guard', legs, 7)).toBe('bin/ci revert-guard 7');
  expect(reproFor('lint', ['gcc-14'], 7)).toBe('bin/ci lint');
  expect(reproFor('macos (2)', legs, 7)).toBe('bin/ci macos');
  // macOS's other tests: bin/ci macos would run the fast ones.
  const night = { part: 'unit', args: "-L 'slow|e2e|fuzz'", nightly: true };
  expect(reproFor('macos (slow)', legs, 7, [{ name: 'slow', ...night }])).toBe(
    "bin/test -L 'slow|e2e|fuzz'",
  );
  expect(reproFor('fuzz (1)', legs, 7)).toBe('bin/ci fuzz');
  expect(reproFor('check', legs, 7)).toBe('');
});

// Failure first: `bin/ci fuzz` fuzzes every target anew, from the seeds, and may find nothing.
test('a fuzz job: the target, its input, the artifact, the report, and the command that replays it', async () => {
  const w = world([
    { id: '105', name: 'fuzz (3)', conclusion: 'failure', log: fixture('fuzz.log') },
    { id: '106', name: 'fuzz (1)', conclusion: 'failure', log: 'x\n##[error]no compiler\n' },
  ]);
  expect(await ciFailures(w.deps, { run: '41' }, plain)).toBe(1);
  const [crash = '', build = ''] = w.text().split(/^(?=fuzz \()/m);
  expect(crash).toContain('fuzz (3) (ci) · failure · repro: ci/fuzz.sh --replay 41\n');
  expect(crash).toContain(
    '  fuzz: globs crashed: build/fuzz/crashes/globs-timeout-a0e351ee · artifact fuzz-crashes-3',
  );
  expect(crash).toContain('ERROR: libFuzzer: timeout after 25 seconds');
  expect(crash).toContain('src/lol/text/glob.cpp:88:21');
  expect(crash).toContain('SUMMARY: libFuzzer: timeout');
  expect(build).toContain('repro: bin/ci fuzz\n'); // it crashed on nothing
});

test('each failed job: conclusion, the steps that did not succeed, stage, cause, repro, rerun line; exit 1', async () => {
  const w = world([tsan, setup, cancelled]);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  const text = w.text();
  expect(text).toContain(
    'bin/check (tsan) (ci) · failure · repro: bin/ci tsan\n  step Run bin/check: failure\n',
  );
  expect(text).toContain('  bin/check: tsan tests is red after 110s');
  expect(text).toContain('  WARNING: ThreadSanitizer: data race (pid=7302)\n');
  expect(text).toContain('  rerun: gh run rerun 41 --job 101\n');
  expect(text).toContain(
    'bin/check (tidy-3) (ci) · failure · repro: bin/ci tidy-3\n  step Run bin/setup: failure\n  Process completed with exit code 128.\n',
  );
  expect(text).toContain(
    'bin/check (tidy-1) (ci) · cancelled · repro: bin/ci tidy-1\n  step Run bin/check --only tidy: cancelled\n',
  );
  // No class, no re-run advice of its own: the reader decides.
  expect(text).not.toMatch(/infra|· code/);
  expect(w.out.at(-1)).toBe('bin/ci-failures: #7 at aaaaaaaaa: 3 failed job(s)\n');
});

test('what `stop` has ended is not reported; a leg red by itself is, and one cancelled otherwise', async () => {
  const lint: Job = { ...setup, id: '110', name: 'lint' };
  const report = async (stop: string): Promise<string | undefined> => {
    const w = world([
      lint,
      tsan,
      cancelled,
      { ...setup, id: '111', name: 'stop', conclusion: stop },
    ]);
    expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
    expect(w.text()).toContain('lint (ci) · failure · repro: bin/ci lint\n');
    expect(w.text()).toContain('bin/check (tsan) (ci) · failure');
    return w.out.at(-1);
  };
  expect(await report('success')).toBe('bin/ci-failures: #7 at aaaaaaaaa: 2 failed job(s)\n');
  expect(await report('cancelled')).toBe('bin/ci-failures: #7 at aaaaaaaaa: 2 failed job(s)\n');
  expect(await report('skipped')).toBe('bin/ci-failures: #7 at aaaaaaaaa: 3 failed job(s)\n');
});

test('a timed-out job with nothing recognised shows its last lines; nothing failed is exit 0', async () => {
  const w = world([timedOut]);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  expect(w.text()).toContain(
    '· timed_out · repro: bin/ci gcc-14\n  step Run bin/check --only asan: cancelled\n  (no cause recognised; the log ends:)\n  [120/399] Building CXX object x.o\n',
  );
  expect(await ciFailures(world([]).deps, { pr: 7 }, plain)).toBe(0);
});

test("the jobs are read for the attempt it saw, never a later one's", async () => {
  const w = world([setup], { attempt2: [{ ...tsan, id: '201' }] });
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  expect(w.state.jobReads).toContain('41/1');
  expect(w.state.jobReads).not.toContain('41/2');
  expect(w.text()).not.toContain('tsan');
});

test('--json: stdout is only the array, the summary on stderr', async () => {
  const w = world([setup]);
  expect(await ciFailures(w.deps, { run: '41' }, { json: true })).toBe(1);
  const [job] = JSON.parse(w.text()) as Record<string, unknown>[];
  expect(job).toMatchObject({
    run: '41',
    attempt: 1,
    workflow: 'ci',
    job: '102',
    name: 'bin/check (tidy-3)',
    conclusion: 'failure',
    steps: [{ name: 'Run bin/setup', conclusion: 'failure' }],
    repro: 'bin/ci tidy-3',
    log: '',
  });
  expect(w.notes.join('')).toBe('bin/ci-failures: run 41: 1 failed job(s)\n');
});

test('an older gh without the flag for escape sequences is asked again without it', async () => {
  const w = world([setup], { oldGh: true });
  await ciFailures(w.deps, { run: '41' }, plain);
  expect(w.text()).toContain('fatal: unable to access');
  expect(w.text()).not.toContain('log unavailable');
});

test('a log GitHub fails to serve says so, and the other jobs are still read', async () => {
  const w = world([{ ...setup, log: undefined }, tsan]);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  expect(w.text()).toMatch(
    /log unavailable: gh api .*jobs\/102\/logs failed \(1\): HTTP 502: Bad Gateway/,
  );
  expect(w.text()).toContain('WARNING: ThreadSanitizer');
});

test('nothing is cached: each invocation reads the logs again and leaves no file', async () => {
  const before = readdirSync(tmpdir()).filter((f) => f.startsWith('lol-ci-failures-'));
  const w = world([tsan]);
  await ciFailures(w.deps, { pr: 7 }, plain);
  await ciFailures(w.deps, { pr: 7 }, plain);
  expect(w.state.logReads).toBe(2);
  expect(readdirSync(tmpdir()).filter((f) => f.startsWith('lol-ci-failures-'))).toEqual(before);
});

test('--save: a directory it creates, never an existing one; the logs cleaned in it', async () => {
  const parent = fresh();
  expect(() => claimSave(parent)).toThrow('exists: give a new path');
  const dir = claimSave(join(parent, 'logs'));
  const w = world([tsan]);
  await ciFailures({ ...w.deps, save: dir }, { pr: 7 }, plain);
  expect(readdirSync(dir)).toEqual(['41-1-101.log']);
  const saved = readFileSync(join(dir, '41-1-101.log'), 'utf8');
  expect(saved).toContain('bin/check: tsan tests is red after 110s');
  expect(saved).not.toContain(String.fromCharCode(27));
  expect(w.text()).toContain(`  log: ${join(dir, '41-1-101.log')}\n`);
});

test('names from GitHub never reach the terminal with their control characters', async () => {
  const w = world([
    {
      ...tsan,
      name: 'bin/check (x\x1b]0;owned\x07\x1b[2J)',
      steps: [{ name: 'Run \x1b[2Kx', conclusion: 'failure' }],
    },
  ]);
  await ciFailures(w.deps, { pr: 7 }, plain);
  expect(w.text()).toContain('bin/check (x) (ci) · failure');
  expect(w.text()).toContain('  step Run x: failure\n');
  expect(w.text()).not.toContain('\x1b');
});

test('--repo: the PR, the runs, the jobs and the logs are all that repo', async () => {
  const w = world([setup], { repo: 'acme/app' });
  await ciFailures({ ...w.deps, otherRepo: true }, { pr: 7 }, plain);
  const gh = w.calls.filter((c) => c.startsWith('gh '));
  for (const c of gh) {
    if (c.startsWith('gh pr ')) expect(c.endsWith(' --repo acme/app')).toBe(true);
    else expect(c).toContain('repos/acme/app/');
  }
  expect(w.text()).toContain('repro: -');
});
