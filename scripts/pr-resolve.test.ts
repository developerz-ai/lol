import { expect, test } from 'bun:test';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { resolvePr } from './pr-resolve';

const threads = [
  { id: 'T1', isResolved: false, path: 'a.cpp', line: 3, comments: 2, lastAuthor: 'me' },
  { id: 'T2', isResolved: false, path: 'b.cpp', line: 9, comments: 1, lastAuthor: 'bot' },
  { id: 'T3', isResolved: true, path: 'c.cpp', line: 1, comments: 4, lastAuthor: 'me' },
  // The reviewer followed up after the reply: not answered.
  { id: 'T4', isResolved: false, path: 'd.cpp', line: 5, comments: 3, lastAuthor: 'bot' },
];

const setup = () => {
  const mutations: Record<string, string>[] = [];
  const fake = fakeRunner((argv, o) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api user')) return { stdout: 'me\n' };
    if (cmd.startsWith('gh api graphql --paginate'))
      return { stdout: threads.map((t) => JSON.stringify(t)).join('\n') };
    if (cmd === 'gh api graphql --input -') {
      const doc = JSON.parse(o.input ?? '{}') as { variables: Record<string, string> };
      mutations.push(doc.variables);
      const data = Object.fromEntries(
        Object.keys(doc.variables).map((k) => [`s${k.slice(1)}`, {}]),
      );
      return { stdout: JSON.stringify({ data }) };
    }
    return undefined;
  });
  const out: string[] = [];
  return { gh: new Gh(fake.run), fake, mutations, out, write: (t: string) => out.push(t) };
};

test('an unanswered thread stays open and the exit says so', async () => {
  const s = setup();
  expect(await resolvePr(s.gh, 7, false, s.write)).toBe(1);
  // One batched mutation holding only the answered thread.
  expect(s.mutations).toEqual([{ t0: 'T1' }]);
  expect(s.out.join('')).toContain('open, not answered by me: b.cpp:9');
  expect(s.out.join('')).toContain('open, not answered by me: d.cpp:5');
  expect(s.out.join('')).toContain('resolved 1, 2 still open on #7');
});

test('--list resolves nothing and shows the unresolved threads', async () => {
  const s = setup();
  expect(await resolvePr(s.gh, 7, true, s.write)).toBe(1);
  expect(s.mutations).toEqual([]);
  expect(s.out.join('')).toBe(
    'T1 a.cpp:3 replies=1\nT2 b.cpp:9 replies=0\nT4 d.cpp:5 replies=2\nbin/pr-resolve: 3 unresolved thread(s) on #7\n',
  );
});

test("a thread's path is printed without its control characters", async () => {
  threads.push({
    id: 'T5',
    isResolved: false,
    path: 'e\x1b]0;x\x07.cpp',
    line: 1,
    comments: 1,
    lastAuthor: 'bot',
  });
  try {
    const s = setup();
    await resolvePr(s.gh, 7, true, s.write);
    expect(s.out.join('')).toContain('T5 e.cpp:1 replies=0\n');
  } finally {
    threads.pop();
  }
});
