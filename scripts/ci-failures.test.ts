import { afterEach, expect, test } from 'bun:test';
import { mkdtempSync, readdirSync, readFileSync, rmSync } from 'node:fs';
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
  /** The failed step's name: default "Run bin/check" for a failure, none otherwise. */
  failedStep?: string;
  /** undefined: GitHub fails the log read (HTTP 502). */
  log?: string | undefined;
}

/** A second workflow on the head, sharing ci's display name (another file, another id). */
interface Other {
  status: string;
  jobs: Job[];
  after?: Job[];
}

/** A PR whose head has one ci run; `after` is what its jobs look like once the run ended. */
const world = (jobs: Job[], status = 'completed', after?: Job[], repo?: string, other?: Other) => {
  const state = { status, jobs, other, logReads: 0, watched: 0, reruns: [] as string[] };
  const jobLines = (list: Job[]) =>
    list
      .map((j) =>
        JSON.stringify({
          id: j.id,
          name: j.name,
          status: 'completed',
          conclusion: j.conclusion,
          steps: j.steps ?? 20,
          failedSteps: j.failedSteps ?? (j.conclusion === 'failure' ? 1 : 0),
          failedStep: j.failedStep ?? (j.conclusion === 'failure' ? `Run bin/check` : ''),
        }),
      )
      .join('\n');
  const ci = '.github/workflows/ci.yml';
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
          { id: '40', workflowId: '1', workflow: 'ci', path: ci, attempt: 1, status: 'completed' },
          { id: '41', workflowId: '1', workflow: 'ci', path: ci, attempt: 1, status: state.status },
          {
            id: '39',
            workflowId: '3',
            workflow: 'pages',
            path: 'p.yml',
            attempt: 1,
            status: 'completed',
          },
          ...(state.other === undefined
            ? []
            : [
                {
                  id: '42',
                  workflowId: '2',
                  attempt: 1,
                  workflow: 'ci',
                  path: 'x.yml',
                  status: state.other.status,
                },
              ]),
        ]
          .map((r) => JSON.stringify(r))
          .join('\n'),
      };
    if (cmd.startsWith('gh api repos/{owner}/{repo}/actions/runs/41 '))
      return {
        stdout: JSON.stringify({
          id: '41',
          workflowId: '1',
          attempt: 1,
          workflow: 'ci',
          path: ci,
          status: state.status,
          conclusion: '',
        }),
      };
    if (cmd.startsWith('gh api repos/{owner}/{repo}/actions/runs/42 ') && state.other !== undefined)
      return {
        stdout: JSON.stringify({
          id: '42',
          workflowId: '2',
          workflow: 'ci',
          path: 'x.yml',
          attempt: 1,
          status: state.other.status,
          conclusion: '',
        }),
      };
    if (cmd.includes('actions/runs/39/jobs')) return { stdout: '' };
    if (cmd.includes('actions/runs/41/jobs')) return { stdout: jobLines(state.jobs) };
    if (cmd.includes('actions/runs/42/jobs')) return { stdout: jobLines(state.other?.jobs ?? []) };
    const log = /actions\/jobs\/(\d+)\/logs/.exec(cmd)?.[1];
    if (log !== undefined) {
      state.logReads += 1;
      const job = [...state.jobs, ...(state.other?.jobs ?? [])].find((j) => j.id === log);
      if (job?.log === undefined) return { code: 1, stderr: 'HTTP 502: Bad Gateway' };
      return { stdout: job.log };
    }
    if (cmd.startsWith('gh run watch 42') && state.other !== undefined) {
      state.watched += 1;
      state.other.status = 'completed';
      if (state.other.after !== undefined) state.other.jobs = state.other.after;
      return { stdout: 'run 42 completed\n' };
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
  const notes: string[] = [];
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
    note: (t) => notes.push(t),
  };
  return { deps, state, out, notes, calls, text: () => out.join('') };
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
  failedStep: 'Run bin/setup',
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
  expect(text).toContain('  log: 41-1/101.log\n');
  expect(text).toContain(
    'bin/check (tidy-3) (ci) · infra (the setup step "Run bin/setup" failed) · repro: bin/ci tidy-3\n',
  );
  // The aggregate check only repeats the legs' verdict.
  expect(text).not.toContain('check (ci) ·');
  expect(w.out.at(-1)).toBe(
    'bin/ci-failures: #7 at aaaaaaaaa: 2 failed job(s): 1 code, 0 setup, 1 infra\n',
  );
  // The log is clean on disk and downloaded once: a second look reads the file.
  const saved = readFileSync(join(w.deps.dir, '41-1', '101.log'), 'utf8');
  expect(saved).not.toContain(String.fromCharCode(27));
  expect(saved).not.toMatch(/^\d{4}-\d\d-\d\dT/m);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  // Three logs (the aggregate's too: it is shown when it failed on its own), each once.
  expect(w.state.logReads).toBe(3);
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
    log: '41-1/102.log',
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
  expect(w.text()).toContain(
    '--rerun-infra refused: after the runs ended: bin/check (tsan) is code',
  );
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

test('a log GitHub fails to serve is "log unavailable": never evidence, never re-run', async () => {
  const w = world([{ ...network, log: undefined }]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(1);
  expect(w.text()).toContain('bin/check (tidy-3) (ci) · infra (log unavailable: gh api');
  expect(w.notes.join('') + w.text()).toContain(
    '--rerun-infra refused: bin/check (tidy-3) is unreadable',
  );
  expect(w.state.reruns).toEqual([]);
});

test("the aggregate check is shown when its own log has a failure, or in another repo's workflow", async () => {
  const real: Job = { ...aggregate, log: fixture('catch2.log') };
  const w = world([network, real]);
  expect(await ciFailures(w.deps, { pr: 7 }, plain)).toBe(1);
  expect(w.text()).toContain('check (ci) · code · repro: -');
  const other = world([network, aggregate], 'completed', undefined, 'acme/app');
  await ciFailures({ ...other.deps, otherRepo: true }, { pr: 7 }, plain);
  expect(other.text()).toContain('check (ci) · code');
  expect(other.text()).toContain('bin/check (tidy-3) (ci) · infra');
  expect(other.text()).toContain('repro: -');
});

test('--json keeps stdout pure JSON: the summary and a refusal go to stderr', async () => {
  const w = world([tsan, network]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: true, rerunInfra: true })).toBe(1);
  expect((JSON.parse(w.text()) as unknown[]).length).toBe(2);
  expect(w.notes.join('')).toContain('--rerun-infra refused: bin/check (tsan) is code');
});

test('workflows are told apart by id, and a re-run waits for every run of the head', async () => {
  // ci-extra shares ci's display name; it is still going and ends with a code failure.
  const w = world([cancelled], 'completed', undefined, undefined, {
    status: 'in_progress',
    jobs: [],
    after: [{ ...tsan, id: '201' }],
  });
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(1);
  expect(w.state.watched).toBe(1);
  expect(w.state.reruns).toEqual([]);
  expect(w.out.at(-1)).toContain('after the runs ended: bin/check (tsan) is code');
});

test('two invocations reading the same job at once each publish a whole log, nothing left over', async () => {
  const w = world([tsan]);
  const [a, b] = await Promise.all([
    ciFailures(w.deps, { pr: 7 }, plain),
    ciFailures(w.deps, { pr: 7 }, plain),
  ]);
  expect([a, b]).toEqual([1, 1]);
  expect(readdirSync(join(w.deps.dir, '41-1'))).toEqual(['101.log']);
  expect(readFileSync(join(w.deps.dir, '41-1', '101.log'), 'utf8')).toContain(
    'bin/check: tsan tests is red after 110s',
  );
});

test('--json --rerun-infra: infra only, then a code failure ends the watch: the final JSON has it', async () => {
  const w = world([cancelled], 'in_progress', [cancelled, tsan]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: true, rerunInfra: true })).toBe(1);
  const jobs = JSON.parse(w.text()) as { name: string; class: string }[];
  expect(jobs.map((j) => [j.name, j.class])).toEqual([
    ['bin/check (tidy-1)', 'infra'],
    ['bin/check (tsan)', 'code'],
  ]);
  expect(w.notes.join('')).toContain('--rerun-infra refused: after the runs ended');
  expect(w.state.reruns).toEqual([]);
});

test('two invocations on different runs at once each publish their own logs', async () => {
  const w = world([tsan], 'completed', undefined, undefined, {
    status: 'completed',
    jobs: [{ ...network, id: '202' }],
  });
  const [a, b] = await Promise.all([
    ciFailures(w.deps, { run: '41' }, plain),
    ciFailures(w.deps, { run: '42' }, plain),
  ]);
  expect([a, b]).toEqual([1, 3]);
  expect(readdirSync(join(w.deps.dir, '41-1'))).toEqual(['101.log']);
  expect(readdirSync(join(w.deps.dir, '42-1'))).toEqual(['202.log']);
});

test('names from GitHub never reach the terminal with their control characters', async () => {
  const w = world([{ ...tsan, name: 'bin/check (x\x1b]0;owned\x07\x1b[2J)' }]);
  await ciFailures(w.deps, { pr: 7 }, plain);
  expect(w.text()).toContain('bin/check (x) (ci) · code');
  expect(w.text()).not.toContain('\x1b');
});

test("lol's aggregate stays when it is setup (exit 75): no re-run beside an infra leg", async () => {
  const w = world([network, { ...aggregate, log: fixture('setup-missing.log') }]);
  expect(await ciFailures(w.deps, { pr: 7 }, { json: false, rerunInfra: true })).toBe(1);
  expect(w.text()).toContain('check (ci) · setup');
  expect(w.state.reruns).toEqual([]);
});
