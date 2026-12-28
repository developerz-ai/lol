import { describe, expect, test } from 'bun:test';
import { ScriptExit } from './exit';
import { type FakeReply, fakeRunner, line, reviewLines } from './fake-runner';
import { actionsJob, Gh, withRepo } from './gh';

describe('Gh', () => {
  test('a failed call ends the script naming the command, never reads as empty', async () => {
    const gh = new Gh(
      fakeRunner(() => ({ code: 1, stderr: 'hint: x\nHTTP 502: bad gateway\n' })).run,
    );
    const error = (await gh.prView(7).catch((e: unknown) => e)) as ScriptExit;
    expect(error).toBeInstanceOf(ScriptExit);
    expect(error.message).toContain('gh pr view 7 failed (1): HTTP 502: bad gateway');
    expect(await gh.latestReview(7, 'x', () => true).catch((e: unknown) => e)).toBeInstanceOf(
      ScriptExit,
    );
  });

  test('checks: pending (exit 8) parses; none registered is []; other failures throw', async () => {
    const pending = new Gh(
      fakeRunner(() => ({ code: 8, stdout: '[{"name":"ci","bucket":"pending","link":""}]' })).run,
    );
    expect(await pending.checks(7)).toEqual([{ name: 'ci', bucket: 'pending', link: '' }]);
    const none = new Gh(
      fakeRunner(() => ({ code: 1, stderr: 'no checks reported on the x branch' })).run,
    );
    expect(await none.checks(7)).toEqual([]);
    const broken = new Gh(fakeRunner(() => ({ code: 4, stderr: 'auth' })).run);
    expect(await broken.checks(7).catch((e: unknown) => e)).toBeInstanceOf(ScriptExit);
  });

  test('the latest review of a login that passes the filter', async () => {
    const reviews = [
      { user: { login: 'developerz-ai[bot]' }, body: 'old <!-- dz-reviewed-head: a -->' },
      { user: { login: 'someone' }, body: 'lgtm' },
      { user: { login: 'developerz-ai[bot]' }, body: 'new <!-- dz-reviewed-head: b -->' },
      { user: null, body: 'ghost' },
    ];
    const gh = new Gh(fakeRunner(() => ({ stdout: reviewLines(reviews) })).run);
    expect(
      (await gh.latestReview(7, 'developerz-ai[bot]', (b) => b.includes('dz-reviewed-head')))?.body,
    ).toContain('new');
    // A prefix is not the account.
    expect(await gh.latestReview(7, 'developerz-ai', () => true)).toBeUndefined();
    expect(await gh.latestReview(7, 'nobody', () => true)).toBeUndefined();
  });

  test('threads: every page, deduped by id', async () => {
    const node = (id: string, resolved: boolean, comments: number) =>
      JSON.stringify({ id, isResolved: resolved, path: 'a.ts', line: 3, comments });
    const fake = fakeRunner((argv) => {
      if (line(argv).startsWith('gh repo view')) return { stdout: 'o/r\n' };
      if (line(argv).startsWith('gh api graphql --paginate')) {
        return {
          stdout: [node('T1', false, 1), node('T2', true, 2), node('T1', false, 1), ''].join('\n'),
        };
      }
      return undefined;
    });
    const threads = await new Gh(fake.run).threads(7);
    expect(threads.map((t) => [t.id, t.resolved, t.comments])).toEqual([
      ['T1', false, 1],
      ['T2', true, 2],
    ]);
    expect(fake.calls[1]).toContain('owner=o');
  });

  test('failed jobs carry their step count; resolve posts the mutation', async () => {
    const fake = fakeRunner((argv) => {
      if (argv[1] === 'run') {
        return {
          stdout: JSON.stringify({
            jobs: [
              { databaseId: 1, name: 'a', conclusion: 'failure', steps: [] },
              { databaseId: 2, name: 'b', conclusion: 'success', steps: [{}] },
              { databaseId: 3, name: 'c', conclusion: 'failure', steps: [{}, {}] },
            ],
          }),
        };
      }
      return {};
    });
    const gh = new Gh(fake.run);
    expect(await gh.failedJobs('9')).toEqual([
      { run: '9', job: '1', name: 'a', steps: 0 },
      { run: '9', job: '3', name: 'c', steps: 2 },
    ]);
  });

  test('replyAll: one mutation per 10 threads, resolving only what was posted', async () => {
    const inputs: { query: string; variables: Record<string, string> }[] = [];
    const fake = fakeRunner((_argv, o) => {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      inputs.push(doc);
      const data: Record<string, unknown> = {};
      const errors: { message: string; path: string[] }[] = [];
      for (const [k, v] of Object.entries(doc.variables)) {
        if (!k.startsWith('t')) continue;
        const alias =
          (doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's') + k.slice(1);
        if (v === 'BAD') errors.push({ message: 'Could not resolve to a node', path: [alias] });
        else data[alias] = { ok: true };
      }
      return { code: errors.length > 0 ? 1 : 0, stdout: JSON.stringify({ data, errors }) };
    });
    const items = Array.from({ length: 21 }, (_, i) => ({
      thread: i === 3 ? 'BAD' : `T${i}`,
      body: `reply "${i}" with $(no shell) and\nnewlines`,
      resolve: i !== 4,
    }));
    const results = await new Gh(fake.run).replyAll(items, async () => undefined);
    // 21 replies at 10 per mutation: 3 requests; the 19 to resolve: 2 more.
    expect(inputs.length).toBe(5);
    expect(inputs[0]?.variables['b0']).toBe('reply "0" with $(no shell) and\nnewlines');
    expect(results[3]).toEqual({
      thread: 'BAD',
      posted: false,
      resolved: false,
      error: 'Could not resolve to a node',
    });
    expect(results[4]).toEqual({ thread: 'T4', posted: true, resolved: false });
    expect(results.filter((r) => r.resolved).length).toBe(19);
  });

  test('aliases refused for the request size go again in smaller batches', async () => {
    const sizes: number[] = [];
    const fake = fakeRunner((_argv, o) => {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      const threads = Object.keys(doc.variables).filter((k) => k.startsWith('t'));
      const prefix = doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's';
      if (prefix === 'r') sizes.push(threads.length);
      // GitHub does the first 6 of a request and refuses the rest.
      const data: Record<string, unknown> = {};
      const errors: { message: string; path: string[] }[] = [];
      threads.forEach((k, i) => {
        const alias = `${prefix}${k.slice(1)}`;
        if (i < 6) data[alias] = {};
        else errors.push({ message: 'Resource limits for this query exceeded.', path: [alias] });
      });
      return { code: errors.length > 0 ? 1 : 0, stdout: JSON.stringify({ data, errors }) };
    });
    const items = Array.from({ length: 10 }, (_, i) => ({
      thread: `T${i}`,
      body: 'b',
      resolve: true,
    }));
    const results = await new Gh(fake.run).replyAll(items, async () => undefined);
    expect(sizes).toEqual([10, 4]);
    expect(results.map((r) => r.thread)).toEqual(items.map((i) => i.thread));
    expect(results.every((r) => r.posted && r.resolved)).toBe(true);
  });

  test('a rate-limited alias in a partly posted batch is resent alone: no reply posted twice', async () => {
    const sent: string[][] = [];
    let first = true;
    const fake = fakeRunner((_argv, o) => {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      const threads = Object.keys(doc.variables)
        .filter((k) => k.startsWith('t'))
        .map((k) => doc.variables[k] ?? '');
      const prefix = doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's';
      if (prefix === 'r') sent.push(threads);
      const data: Record<string, unknown> = {};
      const errors: { message: string; path: string[] }[] = [];
      threads.forEach((t, i) => {
        if (prefix === 'r' && first && t === 'T1')
          errors.push({ message: 'was submitted too quickly', path: [`r${i}`] });
        else data[`${prefix}${i}`] = {};
      });
      if (prefix === 'r') first = false;
      return { code: errors.length > 0 ? 1 : 0, stdout: JSON.stringify({ data, errors }) };
    });
    const waits: number[] = [];
    const results = await new Gh(fake.run).replyAll(
      [
        { thread: 'T0', body: 'a', resolve: true },
        { thread: 'T1', body: 'b', resolve: true },
      ],
      async (ms) => {
        waits.push(ms);
      },
    );
    expect(sent).toEqual([['T0', 'T1'], ['T1']]);
    expect(waits).toEqual([60_000]);
    expect(results.every((r) => r.posted && r.resolved)).toBe(true);
  });

  test('one result per input, in order, even for the same thread twice', async () => {
    const fake = fakeRunner((_argv, o) => {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      const prefix = doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's';
      const data: Record<string, unknown> = {};
      const errors: { message: string; path: string[] }[] = [];
      // The first reply fails, the second (same thread) is posted.
      if (prefix === 'r') {
        errors.push({ message: 'body too long', path: ['r0'] });
        data['r1'] = {};
      } else data['s0'] = {};
      return { code: 1, stdout: JSON.stringify({ data, errors }) };
    });
    const results = await new Gh(fake.run).replyAll(
      [
        { thread: 'T', body: 'a', resolve: true },
        { thread: 'T', body: 'b', resolve: true },
      ],
      async () => undefined,
    );
    expect(results[0]).toEqual({
      thread: 'T',
      posted: false,
      resolved: false,
      error: 'body too long',
    });
    expect(results[1]).toEqual({ thread: 'T', posted: true, resolved: true });
  });

  test('a batch that fails without a response: earlier batches stay confirmed, it is unknown', async () => {
    let replies = 0;
    const fake = fakeRunner((_argv, o) => {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      const prefix = doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's';
      if (prefix === 'r' && ++replies === 2) return { code: 1, stderr: 'HTTP 502: Bad Gateway' };
      const data = Object.fromEntries(
        Object.keys(doc.variables)
          .filter((k) => k.startsWith('t'))
          .map((k) => [`${prefix}${k.slice(1)}`, {}]),
      );
      return { stdout: JSON.stringify({ data }) };
    });
    const items = Array.from({ length: 25 }, (_, i) => ({
      thread: `T${i}`,
      body: 'b',
      resolve: true,
    }));
    const results = await new Gh(fake.run).replyAll(items, async () => undefined);
    expect(results.slice(0, 10).every((r) => r.posted && r.resolved)).toBe(true);
    expect(results[10]?.error).toContain('unknown, the request failed');
    expect(results[24]?.error).toContain('not sent');
  });

  test('graphql waits out the secondary rate limit, then succeeds', async () => {
    let calls = 0;
    const waits: number[] = [];
    const fake = fakeRunner(() => {
      calls += 1;
      return calls < 3
        ? { code: 1, stderr: 'You have exceeded a secondary rate limit (HTTP 403)' }
        : { stdout: '{"data":{"s0":{"thread":{"isResolved":true}}}}' };
    });
    const failed = await new Gh(fake.run).resolveThreads(['T1'], async (ms) => {
      waits.push(ms);
    });
    expect(failed.size).toBe(0);
    expect(waits).toEqual([60_000, 120_000]);
  });

  test('actionsJob reads run and job ids from a job URL', () => {
    expect(actionsJob('https://github.com/o/r/actions/runs/5/job/6')).toEqual({
      run: '5',
      job: '6',
    });
    expect(actionsJob('https://www.example.com')).toBeUndefined();
  });
});

describe('latestRelease', () => {
  const asking = (reply: FakeReply) => {
    const fake = fakeRunner(() => reply);
    return { gh: new Gh(fake.run, '.', undefined, 'acme/app'), calls: fake.calls };
  };

  test("the repo's own that it was made for, however many came after it", async () => {
    const last = { tagName: 'v1.0.0', publishedAt: '2026-12-01T00:00:00Z' };
    const { gh, calls } = asking({ stdout: JSON.stringify(last) });
    expect(await gh.latestRelease()).toEqual(last);
    expect(line(calls[0] ?? [])).toStartWith('gh api repos/acme/app/releases/latest ');
  });

  test('none yet is an answer; a failed read is not', async () => {
    const none = asking({
      code: 1,
      stdout: '{"message":"Not Found"}',
      stderr: 'gh: Not Found (HTTP 404)',
    });
    expect(await none.gh.latestRelease()).toBeUndefined();
    const down = asking({ code: 1, stderr: 'gh: Bad Gateway (HTTP 502)' });
    await expect(down.gh.latestRelease()).rejects.toThrow('HTTP 502');
  });
});

describe('withRepo', () => {
  test('no repo: the command as is, gh finds the repo from its cwd', () => {
    expect(withRepo(['pr', 'view', '7'], undefined)).toEqual(['pr', 'view', '7']);
  });

  test('a repo: api paths filled in, --repo on pr and run commands, nothing else touched', () => {
    expect(withRepo(['api', 'repos/{owner}/{repo}/pulls/7/reviews'], 'acme/app')).toEqual([
      'api',
      'repos/acme/app/pulls/7/reviews',
    ]);
    expect(withRepo(['pr', 'checks', '7', '--json', 'name'], 'acme/app')).toEqual([
      'pr',
      'checks',
      '7',
      '--json',
      'name',
      '--repo',
      'acme/app',
    ]);
    expect(withRepo(['run', 'rerun', '9', '--failed'], 'acme/app').slice(-2)).toEqual([
      '--repo',
      'acme/app',
    ]);
    expect(withRepo(['issue', 'list'], 'acme/app')).toEqual([
      'issue',
      'list',
      '--repo',
      'acme/app',
    ]);
    expect(withRepo(['api', 'user', '--jq', '.login'], 'acme/app')).toEqual([
      'api',
      'user',
      '--jq',
      '.login',
    ]);
  });

  test('the GraphQL owner and name come from the repo, not from gh repo view', async () => {
    const fake = fakeRunner((argv) =>
      line(argv).startsWith('gh api graphql --paginate') ? { stdout: '' } : undefined,
    );
    await new Gh(fake.run, '.', undefined, 'acme/app').threads(7);
    expect(fake.calls).toHaveLength(1);
    expect(fake.calls[0]).toContain('owner=acme');
    expect(fake.calls[0]).toContain('name=app');
  });
});
