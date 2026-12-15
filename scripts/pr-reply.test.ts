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

test('REST comment ids map to threads; an unknown one fails; one batch posts the rest', async () => {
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
          firstComment: 4925394469,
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
  const code = await replyPr(
    new Gh(fake.run),
    23,
    [
      { thread: '4925394469', body: 'Fixed: x', resolve: true },
      { thread: '1', body: 'Fixed: y', resolve: true },
    ],
    (t) => out.push(t),
  );
  expect(code).toBe(1);
  expect(out.join('')).toContain('PRRT_a: replied, resolved');
  expect(out.join('')).toContain('1: error: no review thread starts with comment 1');
  expect(docs.map((d) => d.variables)).toEqual([
    { t0: 'PRRT_a', b0: 'Fixed: x' },
    { t0: 'PRRT_a' },
  ]);
});
