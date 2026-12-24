import { describe, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { ScriptExit } from './exit';
import { fakeRunner, line } from './fake-runner';
import { patient, quotas } from './quota';

const GONE = 'gh: API rate limit exceeded for user ID 1. (HTTP 403)\n';
const noon = Date.parse('2026-12-23T12:00:00Z');

/** What `gh api -i` prints before the body. */
const headers = (remaining: number, reset: number): string =>
  `HTTP/2.0 403 Forbidden\nX-Ratelimit-Remaining: ${remaining}\r\nX-Ratelimit-Reset: ${reset / 1000}\r\n\r\n{}`;

/** gh whose REST quota is gone until `refill`; `silent`: GitHub's answers have no such headers. */
function github(refill: number, over: { said?: string; silent?: boolean } = {}) {
  let now = noon;
  const told: string[] = [];
  const slept: number[] = [];
  const fake = fakeRunner((argv) => {
    if (line(argv).startsWith('gh api -i')) {
      if (over.silent === true) return { code: 1 };
      // GraphQL has some left, and refills later: not what the wait is for.
      if (argv.includes('graphql')) return { stdout: headers(9, noon + 3_000_000) };
      return { code: 1, stdout: headers(now < refill ? 0 : 5000, refill) };
    }
    if (now < refill) return { code: 1, stderr: over.said ?? GONE };
    return { stdout: 'answer' };
  });
  const run = (left?: number) =>
    patient(fake.run, {
      now: () => now,
      sleep: async (ms) => {
        slept.push(ms);
        now += ms;
      },
      say: (t) => told.push(t),
      ...(left === undefined ? {} : { left: () => left - (now - noon) }),
    });
  return { run, told, slept, calls: fake.calls };
}

describe('a gh call when the hourly quota is gone', () => {
  test('waits for the refill, says until when, and asks again', async () => {
    for (const said of [GONE, 'GraphQL: API rate limit already exceeded for user ID 1.\n']) {
      const g = github(noon + 17 * 60_000, { said });
      const r = await g.run()(['gh', 'api', 'x']);
      expect({ code: r.code, stdout: r.stdout }).toEqual({ code: 0, stdout: 'answer' });
      expect(g.slept).toHaveLength(1);
      expect(g.told.join('')).toContain('quota is used up; it refills at 12:17 UTC');
    }
  });

  test('a refill after the deadline ends the wait at once: timed out, never a verdict', async () => {
    const g = github(noon + 40 * 60_000);
    const error = (await g
      .run(30 * 60_000)(['gh', 'pr', 'view'])
      .catch((e: unknown) => e)) as ScriptExit;
    expect(error.code).toBe(2);
    expect(error.message).toContain('refills at 12:40 UTC');
    expect(g.slept).toEqual([]);
  });

  test('a command that logs to a file: the refusal is read there', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-quota-'));
    try {
      const g = github(noon + 60_000);
      const logFile = join(dir, 'job.log');
      expect((await g.run()(['gh', 'api', 'logs'], { logFile })).code).toBe(0);
      expect(g.slept).toHaveLength(1);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  test('GitHub does not say when: asked again each minute, given up after three', async () => {
    const g = github(Number.POSITIVE_INFINITY, { silent: true });
    expect((await g.run()(['gh', 'api', 'x'])).code).toBe(1);
    expect(g.slept).toHaveLength(3);
  });
});

test('any other failure, and any other program, passes through as it is', async () => {
  const bad = github(noon + 60_000, { said: 'HTTP 404: Not Found' });
  expect((await bad.run()(['gh', 'api', 'x'])).code).toBe(1);
  const git = github(noon + 60_000);
  expect((await git.run()(['git', 'fetch'])).code).toBe(1);
  expect([...bad.slept, ...git.slept]).toEqual([]);
});

test('what is left comes from the headers of an answer, each quota with its refill', async () => {
  const g = github(noon + 60_000);
  expect(await quotas(g.run())).toEqual([
    { api: 'REST', remaining: 0, reset: noon + 60_000 },
    { api: 'GraphQL', remaining: 9, reset: noon + 3_000_000 },
  ]);
  expect(await quotas(github(noon, { silent: true }).run())).toEqual([]);
});
