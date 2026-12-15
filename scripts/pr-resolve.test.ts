import { expect, test } from 'bun:test';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { resolvePr } from './pr-resolve';

const threads = [
  { id: 'T1', isResolved: false, path: 'a.cpp', line: 3, comments: 2 },
  { id: 'T2', isResolved: false, path: 'b.cpp', line: 9, comments: 1 },
  { id: 'T3', isResolved: true, path: 'c.cpp', line: 1, comments: 4 },
];

const setup = () => {
  const fake = fakeRunner((argv) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api graphql --paginate'))
      return { stdout: threads.map((t) => JSON.stringify(t)).join('\n') };
    if (cmd.startsWith('gh api graphql -f id=')) return { stdout: '{}' };
    return undefined;
  });
  const out: string[] = [];
  return { gh: new Gh(fake.run), fake, out, write: (t: string) => out.push(t) };
};

test('an unanswered thread stays open and the exit says so', async () => {
  const s = setup();
  expect(await resolvePr(s.gh, 7, false, s.write)).toBe(1);
  const mutations = s.fake.calls.filter((c) => line(c).startsWith('gh api graphql -f id='));
  expect(mutations.map((c) => c[4])).toEqual(['id=T1']);
  expect(s.out.join('')).toContain('open, no reply yet: b.cpp:9');
  expect(s.out.join('')).toContain('resolved 1, 1 still open on #7');
});

test('--list resolves nothing and shows the unresolved threads', async () => {
  const s = setup();
  expect(await resolvePr(s.gh, 7, true, s.write)).toBe(1);
  expect(s.fake.calls.some((c) => line(c).startsWith('gh api graphql -f id='))).toBe(false);
  expect(s.out.join('')).toBe(
    'T1 a.cpp:3 replies=1\nT2 b.cpp:9 replies=0\nbin/pr-resolve: 2 unresolved thread(s) on #7\n',
  );
});
