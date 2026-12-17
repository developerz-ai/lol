import { expect, test } from 'bun:test';
import type { ScriptExit } from './lib/exit';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { parseReplies, replyPr } from './pr-reply';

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
