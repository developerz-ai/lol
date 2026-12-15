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
