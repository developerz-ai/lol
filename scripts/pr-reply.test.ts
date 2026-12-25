import { describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { ScriptExit } from './lib/exit';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { parseReplies, readExpected, readReplies, replyPr } from './pr-reply';

test('the replies file is checked: an array of thread and non-empty body', () => {
  const bad = (text: string) => {
    try {
      parseReplies(text, true);
    } catch (e) {
      return (e as ScriptExit).code;
    }
    return 0;
  };
  expect(bad('nope')).toBe(64);
  expect(bad('{}')).toBe(64);
  expect(bad('[{"thread":"T1","body":"  "}]')).toBe(64);
  expect(bad('[{"thread":"T1","body":"x","resolve":"yes"}]')).toBe(64);
  expect(
    parseReplies('[{"thread":42,"body":"x"},{"thread":"T2","body":"y","resolve":false}]', true),
  ).toEqual([
    { thread: '42', body: 'x', resolve: true },
    { thread: 'T2', body: 'y', resolve: false },
  ]);
});

const world = () => {
  const docs: { query: string; variables: Record<string, string> }[] = [];
  const fake = fakeRunner((argv, o) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql --paginate') && cmd.includes('nodes{body}'))
      return { stdout: JSON.stringify({ id: 'PRRT_a', bodies: ['the finding'] }) };
    if (cmd.startsWith('gh api graphql --paginate'))
      return {
        stdout: JSON.stringify({
          id: 'PRRT_a',
          isResolved: false,
          path: 'a',
          line: 1,
          comments: 1,
          lastAuthor: 'bot',
          // Past GraphQL's 32-bit Int: carried as a string.
          firstComment: '4925394469',
        }),
      };
    if (cmd === 'gh api graphql --input -') {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      docs.push(doc);
      const prefix = doc.query.includes('addPullRequestReviewThreadReply') ? 'r' : 's';
      const data = Object.fromEntries(
        Object.keys(doc.variables)
          .filter((k) => k.startsWith('t'))
          .map((k) => [`${prefix}${k.slice(1)}`, {}]),
      );
      return { stdout: JSON.stringify({ data }) };
    }
    return undefined;
  });
  const out: string[] = [];
  return { gh: new Gh(fake.run), docs, out, write: (t: string) => out.push(t) };
};

test('a REST comment id maps to its thread: one reply mutation, one resolve', async () => {
  const w = world();
  expect(
    await replyPr(w.gh, 23, [{ thread: '4925394469', body: 'Fixed: x', resolve: true }], w.write),
  ).toBe(0);
  expect(w.out.join('')).toContain('PRRT_a: replied, resolved');
  expect(w.docs.map((d) => d.variables)).toEqual([
    { t0: 'PRRT_a', b0: 'Fixed: x' },
    { t0: 'PRRT_a' },
  ]);
});

test("an unknown id, another PR's thread or a thread twice: nothing is posted, exit 1", async () => {
  for (const entries of [
    [{ thread: '1', body: 'x', resolve: true }],
    [{ thread: 'PRRT_of_pr_24', body: 'x', resolve: true }],
    [
      { thread: 'PRRT_a', body: 'x', resolve: true },
      { thread: '4925394469', body: 'y', resolve: true },
    ],
  ]) {
    const w = world();
    expect(await replyPr(w.gh, 23, entries, w.write)).toBe(1);
    expect(w.docs).toEqual([]);
    expect(w.out.join('')).toContain('nothing posted');
  }
});

/**
 * A PR whose threads keep their comments: reply mutations append to them, and a request can be
 * made to apply its replies and then fail without a response (a 502 or a timeout after the work).
 */
const github = (count: number) => {
  const ids = Array.from({ length: count }, (_, i) => `PRRT_${i}`);
  const comments = new Map(ids.map((id) => [id, ['the finding']]));
  const resolved = new Set<string>();
  const state = { failNextReplyAfterApplying: false, replyRequests: 0 };
  const fake = fakeRunner((argv, o) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql --paginate')) {
      const lines = ids.map((id, i) =>
        cmd.includes('nodes{body}')
          ? JSON.stringify({ id, bodies: comments.get(id) })
          : JSON.stringify({
              id,
              isResolved: resolved.has(id),
              path: 'a',
              line: 1,
              comments: comments.get(id)?.length ?? 0,
              lastAuthor: 'bot',
              firstComment: String(1000 + i),
            }),
      );
      return { stdout: `${lines.join('\n')}\n` };
    }
    if (cmd === 'gh api graphql --input -') {
      const doc = JSON.parse(o.input ?? '{}') as {
        query: string;
        variables: Record<string, string>;
      };
      const reply = doc.query.includes('addPullRequestReviewThreadReply');
      const data: Record<string, unknown> = {};
      for (const [k, thread] of Object.entries(doc.variables)) {
        if (!k.startsWith('t')) continue;
        if (reply) comments.get(thread)?.push(doc.variables[`b${k.slice(1)}`] ?? '');
        else resolved.add(thread);
        data[`${reply ? 'r' : 's'}${k.slice(1)}`] = {};
      }
      if (reply) {
        state.replyRequests += 1;
        if (state.failNextReplyAfterApplying) {
          state.failNextReplyAfterApplying = false;
          return { code: 1, stderr: 'HTTP 502: Bad Gateway' };
        }
      }
      return { stdout: JSON.stringify({ data }) };
    }
    return undefined;
  });
  const out: string[] = [];
  return {
    gh: new Gh(fake.run),
    comments,
    resolved,
    state,
    out,
    write: (t: string) => out.push(t),
  };
};

test('a batch GitHub applied but answered with no response counts as posted, and a re-run posts no duplicate', async () => {
  const g = github(13);
  const entries = Array.from({ length: 13 }, (_, i) => ({
    thread: `PRRT_${i}`,
    body: `Fixed ${i}.`,
    resolve: true,
  }));
  g.state.failNextReplyAfterApplying = true;
  // The first batch of 10 is applied, then the request fails; the last 3 are never sent.
  expect(await replyPr(g.gh, 23, entries, g.write)).toBe(1);
  const first = g.out.join('');
  expect(first).toContain('bin/pr-reply: 10 of 13 replied, 10 of 13 resolved on #23\n');
  expect(first).toContain('PRRT_0: replied, resolved\n');
  expect(first).toMatch(/PRRT_12: error: not on the thread: not sent.*; a re-run posts it\n/);
  expect(g.resolved.has('PRRT_0')).toBe(true);

  g.out.length = 0;
  expect(await replyPr(g.gh, 23, entries, g.write)).toBe(0);
  expect(g.out.join('')).toContain('bin/pr-reply: 13 of 13 replied, 13 of 13 resolved on #23\n');
  expect(g.out.join('')).toContain('PRRT_0: already replied, resolved\n');
  for (const [i, id] of entries.map((e) => e.thread).entries())
    expect(g.comments.get(id)).toEqual(['the finding', `Fixed ${i}.`]);
});

test('a reply already on the thread is not posted again; its thread is still resolved', async () => {
  const g = github(2);
  g.comments.get('PRRT_0')?.push('Fixed: x\r\n');
  const before = g.state.replyRequests;
  expect(
    await replyPr(
      g.gh,
      23,
      [
        { thread: 'PRRT_0', body: 'Fixed: x', resolve: true },
        { thread: 'PRRT_1', body: 'Why not: y', resolve: false },
      ],
      g.write,
    ),
  ).toBe(0);
  expect(g.comments.get('PRRT_0')).toEqual(['the finding', 'Fixed: x\r\n']);
  expect(g.comments.get('PRRT_1')).toEqual(['the finding', 'Why not: y']);
  expect(g.state.replyRequests - before).toBe(1);
  expect([...g.resolved]).toEqual(['PRRT_0']);
  expect(g.out.join('')).toContain('bin/pr-reply: 2 of 2 replied, 1 of 1 resolved on #23\n');
});

describe('coverage: nothing is posted unless the replies answer exactly the expected threads', () => {
  const reply = (thread: string) => ({ thread, body: `Fixed ${thread}.`, resolve: true });

  test('an open thread without a reply is listed, and nothing is posted', async () => {
    const g = github(3);
    expect(await replyPr(g.gh, 23, [reply('PRRT_0'), reply('PRRT_2')], g.write)).toBe(1);
    expect(g.out.join('')).toBe(
      'error: PRRT_1 a:1: open, no reply\nbin/pr-reply: nothing posted: 1 problem(s); fix the replies\n',
    );
    expect(g.state.replyRequests).toBe(0);
  });

  test('a thread answered twice, and a reply to a resolved thread, are each listed', async () => {
    const g = github(3);
    g.resolved.add('PRRT_2');
    const out = await replyPr(
      g.gh,
      23,
      [reply('PRRT_0'), reply('PRRT_1'), { ...reply('1001'), body: 'again' }, reply('PRRT_2')],
      g.write,
    );
    expect(out).toBe(1);
    expect(g.out.join('')).toContain('error: 1001: thread PRRT_1 appears twice\n');
    expect(g.state.replyRequests).toBe(0);
  });

  test('a reply to a resolved thread does not stand in for the open one it was meant for', async () => {
    const g = github(2);
    g.resolved.add('PRRT_1');
    expect(await replyPr(g.gh, 23, [reply('PRRT_1')], g.write)).toBe(1);
    expect(g.out.join('')).toContain('PRRT_0 ');
    expect(g.out.join('')).toContain('open, no reply\n');
    expect(g.state.replyRequests).toBe(0);
  });

  test('a thread resolved since takes no new reply and is named; the others are answered', async () => {
    const g = github(2);
    g.resolved.add('PRRT_1');
    expect(
      await replyPr(g.gh, 23, [reply('PRRT_0'), reply('PRRT_1')], g.write, {
        expect: ['PRRT_0', 'PRRT_1'],
      }),
    ).toBe(0);
    expect(g.out.join('')).toContain('PRRT_1: resolved since, its reply was not posted\n');
    expect(g.out.join('')).toContain('1 of 1 replied, 1 of 1 resolved on #23\n');
    expect(g.comments.get('PRRT_0')).toEqual(['the finding', 'Fixed PRRT_0.']);
    expect(g.comments.get('PRRT_1')).toEqual(['the finding']);

    const h = github(2);
    h.resolved.add('PRRT_1');
    h.comments.get('PRRT_1')?.push('Fixed PRRT_1.');
    expect(
      await replyPr(h.gh, 23, [reply('PRRT_0'), reply('PRRT_1')], h.write, {
        expect: ['PRRT_0', 'PRRT_1'],
      }),
    ).toBe(0);
    expect(h.comments.get('PRRT_1')).toEqual(['the finding', 'Fixed PRRT_1.']);
  });

  test('--expect: the planned set; a thread opened since is not required, one outside it refused', async () => {
    const g = github(3);
    // Planned PRRT_0 and PRRT_1; PRRT_2 came after the listing.
    expect(
      await replyPr(g.gh, 23, [reply('PRRT_0'), reply('PRRT_1')], g.write, {
        expect: ['PRRT_0', '1001'],
      }),
    ).toBe(0);
    expect(g.comments.get('PRRT_2')).toEqual(['the finding']);

    const h = github(3);
    expect(
      await replyPr(h.gh, 23, [reply('PRRT_0'), reply('PRRT_2')], h.write, {
        expect: ['PRRT_0', 'PRRT_of_pr_24'],
      }),
    ).toBe(1);
    expect(h.out.join('')).toContain('error: expected PRRT_of_pr_24: not a review thread on #23\n');
    expect(h.out.join('')).toContain('error: PRRT_2: not an expected thread of #23\n');
    expect(h.state.replyRequests).toBe(0);
  });
});

describe('files', () => {
  const dir = () => mkdtempSync(join(tmpdir(), 'pr-reply-test-'));

  test('a directory of replies is merged, its *.json only, in name order', () => {
    const d = dir();
    try {
      writeFileSync(join(d, 'net.json'), '[{"thread":"T2","body":"b"}]');
      writeFileSync(join(d, 'app.json'), '[{"thread":"T1","body":"a"}]');
      writeFileSync(join(d, 'notes.txt'), 'not replies');
      mkdirSync(join(d, 'sub'));
      writeFileSync(join(d, 'sub', 'x.json'), '[{"thread":"T9","body":"x"}]');
      const extra = join(d, 'sub', 'x.json');
      expect(readReplies([d, extra], true).map((e) => e.thread)).toEqual(['T1', 'T2', 'T9']);
    } finally {
      rmSync(d, { recursive: true, force: true });
    }
  });

  test('a bad file is named; an empty directory is an error', () => {
    const d = dir();
    try {
      writeFileSync(join(d, 'bad.json'), '[{"thread":"T1"}]');
      expect(() => readReplies([d], true)).toThrow(`${join(d, 'bad.json')}: bin/pr-reply: entry 0`);
      rmSync(join(d, 'bad.json'));
      expect(() => readReplies([d], true)).toThrow('no *.json in');
    } finally {
      rmSync(d, { recursive: true, force: true });
    }
  });

  test('--expect reads bin/pr-threads output: threads only, from a file or its split dir', () => {
    const d = dir();
    try {
      writeFileSync(join(d, 'net.json'), JSON.stringify([{ kind: 'thread', thread: 'PRRT_1' }]));
      writeFileSync(
        join(d, 'conversation.json'),
        JSON.stringify([{ kind: 'comment', thread: 'IC_1' }]),
      );
      writeFileSync(join(d, 'old.json'), JSON.stringify([{ thread: 4925394469 }]));
      expect(readExpected(d).sort()).toEqual(['4925394469', 'PRRT_1']);
      expect(readExpected(join(d, 'net.json'))).toEqual(['PRRT_1']);
    } finally {
      rmSync(d, { recursive: true, force: true });
    }
  });
});
