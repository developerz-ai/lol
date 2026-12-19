import { afterEach, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fakeRunner, line } from './lib/fake-runner';
import { Gh } from './lib/gh';
import { parseRules } from './lib/threads';
import { listThreads, type Options } from './pr-threads';

/** What `gh api graphql --paginate … --jq '… | @json'` prints: one JSON line per node, every page. */
const lines = (nodes: readonly object[]): string =>
  `${nodes.map((n) => JSON.stringify(n)).join('\n')}\n`;

const thread = (i: number, over: object = {}) => ({
  id: `PRRT_${i}`,
  path: i % 2 === 0 ? 'src/lol/net/http.cpp' : 'docs/idea/x.md',
  line: i,
  resolved: false,
  body: `${i % 3 === 0 ? '🚫 **critical · bug**' : '**major · bug**'} finding ${i}\n\n<!-- dz-finding:1 -->`,
  author: 'developerz-ai',
  isBot: true,
  lastAuthor: 'developerz-ai',
  at: '2026-12-10T00:00:00Z',
  ...over,
});

const world = (threads: object[], comments: object[] = [], reviews: object[] = []) => {
  const queries: string[] = [];
  const fake = fakeRunner((argv) => {
    const cmd = line(argv);
    if (cmd.startsWith('gh repo view')) return { stdout: 'o/r\n' };
    if (cmd.startsWith('gh api user')) return { stdout: 'me\n' };
    if (cmd.startsWith('gh api graphql --paginate')) {
      const query = argv.find((a) => a.startsWith('query=')) ?? '';
      queries.push(query);
      if (query.includes('reviewThreads(')) return { stdout: lines(threads) };
      if (query.includes('comments(first:100')) return { stdout: lines(comments) };
      if (query.includes('reviews(first:100')) return { stdout: lines(reviews) };
    }
    return undefined;
  });
  const out: string[] = [];
  return { gh: new Gh(fake.run), fake, queries, out, write: (t: string) => out.push(t) };
};

const dirs: string[] = [];
afterEach(() => {
  for (const d of dirs.splice(0)) rmSync(d, { recursive: true, force: true });
});
const options = (over: Partial<Options> = {}): Options => {
  const root = mkdtempSync(join(tmpdir(), 'pr-threads-test-'));
  dirs.push(root);
  return {
    json: false,
    all: false,
    out: join(root, 'round'),
    root,
    allowUnassigned: false,
    ...over,
  };
};

test('every page is read: 250 threads over three pages, a repeated node once', async () => {
  const nodes = Array.from({ length: 250 }, (_, i) => thread(i));
  // gh repeats a node when a thread moves between pages while it reads.
  const w = world([...nodes, nodes[100] as object]);
  expect(await listThreads(w.gh, 7, options(), w.write)).toBe(0);
  expect(w.out.filter((l) => l.startsWith('PRRT_'))).toHaveLength(250);
  expect(w.out.at(-1)).toBe(
    'bin/pr-threads: 250 open thread(s) (84 critical, 166 major), 0 comment(s) and review(s) to answer on #7\n',
  );
  // Each connection is paged by gh on $endCursor, 100 nodes a request.
  expect(w.queries).toHaveLength(3);
  for (const q of w.queries) {
    expect(q).toContain('(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}');
  }
  const paged = w.fake.calls.filter((c) => line(c).startsWith('gh api graphql'));
  expect(paged.every((c) => c.includes('--paginate'))).toBe(true);
});

test('one line each: id, path:line, severity, first line; an answered thread says so', async () => {
  const w = world([
    thread(3),
    thread(4, { body: 'Why a map here?', lastAuthor: 'me' }),
    thread(5, { resolved: true }),
  ]);
  expect(await listThreads(w.gh, 7, options(), w.write)).toBe(0);
  expect(w.out.join('')).toBe(
    [
      'PRRT_3 docs/idea/x.md:3 critical bug: finding 3',
      'PRRT_4 src/lol/net/http.cpp:4 - Why a map here? (answered)',
      'bin/pr-threads: 2 open thread(s) (1 critical, 1 -), 0 comment(s) and review(s) to answer on #7',
      '',
    ].join('\n'),
  );
});

test('conversation comments and review summaries are surfaced, marked', async () => {
  const w = world(
    [thread(1)],
    [
      {
        id: 'IC_q',
        path: '',
        line: null,
        resolved: false,
        body: 'Could this break the release job?',
        author: 'ann',
        isBot: false,
        lastAuthor: 'ann',
        at: '2026-12-11T00:00:00Z',
      },
    ],
    [
      {
        id: 'PRR_s',
        path: '',
        line: null,
        resolved: false,
        body: '<!-- dz-reviewed-head: abc -->\n**Verdict: Changes requested.**',
        author: 'developerz-ai',
        isBot: true,
        lastAuthor: 'developerz-ai',
        at: '2026-12-11T00:00:00Z',
      },
    ],
  );
  expect(await listThreads(w.gh, 7, options(), w.write)).toBe(0);
  const text = w.out.join('');
  expect(text).toContain('IC_q [comment] @ann - Could this break the release job?\n');
  expect(text).toContain('PRR_s [review] @developerz-ai - Verdict: Changes requested.\n');
  expect(text).toContain('1 open thread(s) (1 major), 2 comment(s) and review(s) to answer');
});

test('--json: the documented shape, HTML comments stripped', async () => {
  const w = world([thread(0)]);
  expect(await listThreads(w.gh, 7, options({ json: true }), w.write)).toBe(0);
  expect(JSON.parse(w.out.join(''))).toEqual([
    {
      kind: 'thread',
      thread: 'PRRT_0',
      path: 'src/lol/net/http.cpp',
      line: 0,
      severity: 'critical',
      title: 'bug: finding 0',
      body: '🚫 **critical · bug** finding 0',
      author: 'developerz-ai',
      is_bot: true,
      last_is_ours: false,
    },
  ]);
});

const rules = parseRules(JSON.stringify([{ owner: 'net', paths: ['src/lol/net/**'] }]));

test('--split: a file per owner, unassigned reported and red', async () => {
  const w = world([thread(1), thread(2)]);
  const o = options({ rules });
  expect(await listThreads(w.gh, 7, o, w.write)).toBe(1);
  expect(readdirSync(o.out ?? '').sort()).toEqual([
    'conversation.json',
    'net.json',
    'unassigned.json',
  ]);
  const read = (f: string) =>
    (JSON.parse(readFileSync(join(o.out ?? '', f), 'utf8')) as { thread: string }[]).map(
      (e) => e.thread,
    );
  expect(read('net.json')).toEqual(['PRRT_2']);
  expect(read('unassigned.json')).toEqual(['PRRT_1']);
  expect(w.out.join('')).toContain(
    'error: unassigned: PRRT_1 docs/idea/x.md:1 major bug: finding 1',
  );
  expect(w.out.at(-1)).toContain('1 unassigned; round in');
});

test('--allow-unassigned: the same files, exit 0', async () => {
  const w = world([thread(1), thread(2)]);
  expect(await listThreads(w.gh, 7, options({ rules, allowUnassigned: true }), w.write)).toBe(0);
  expect(w.out.join('')).not.toContain('error:');
});

test('--repo: every call reads that repo, never the checkout gh runs in', async () => {
  const calls: string[] = [];
  const w = world([thread(1)]);
  const gh = new Gh(
    async (argv, o) => {
      calls.push(line(argv));
      return w.fake.run(argv, o);
    },
    '.',
    undefined,
    'acme/app',
  );
  expect(await listThreads(gh, 51, options(), w.write)).toBe(0);
  expect(calls.some((c) => c.startsWith('gh repo view'))).toBe(false);
  const graphql = calls.filter((c) => c.startsWith('gh api graphql'));
  expect(graphql).toHaveLength(3);
  expect(graphql.every((c) => c.includes('owner=acme') && c.includes('name=app'))).toBe(true);
});

test('each --split makes a fresh round dir per owner, name and PR; earlier rounds stay', async () => {
  const w = world([thread(2)]);
  const root = mkdtempSync(join(tmpdir(), 'pr-threads-root-'));
  dirs.push(root);
  const at = new Date(Date.UTC(2026, 11, 19, 8, 31, 6));
  const o = (repo: string): Options => ({
    json: false,
    all: false,
    root,
    rules,
    repo,
    allowUnassigned: true,
    now: () => at,
  });
  const gh = (repo: string) => new Gh(w.fake.run, '.', undefined, repo);
  expect(await listThreads(gh('acme/app'), 7, o('acme/app'), w.write)).toBe(0);
  const first = join(root, 'tmp/lol/pr-threads/acme/app/7/20261219T083106Z');
  expect(w.out.join('')).toContain(
    `next: answer into '${first}/replies'/<owner>.json, then bin/pr-reply 7 --repo acme/app --file '${first}/replies' --expect '${first}'\n`,
  );
  // A draft answer of the first round survives the second split, made in the same second.
  mkdirSync(join(first, 'replies'));
  writeFileSync(join(first, 'replies', 'net.json'), '[]');
  expect(await listThreads(gh('acme/app'), 7, o('acme/app'), w.write)).toBe(0);
  expect(readdirSync(join(root, 'tmp/lol/pr-threads/acme/app/7')).sort()).toEqual([
    '20261219T083106Z',
    '20261219T083106Z-2',
  ]);
  expect(readFileSync(join(first, 'replies', 'net.json'), 'utf8')).toBe('[]');
  // Two repos whose joined names would collide keep apart.
  await listThreads(gh('acme-tools/app'), 7, o('acme-tools/app'), w.write);
  await listThreads(gh('acme/tools-app'), 7, o('acme/tools-app'), w.write);
  expect(readdirSync(join(root, 'tmp/lol/pr-threads')).sort()).toEqual(['acme', 'acme-tools']);
  expect(readdirSync(join(root, 'tmp/lol/pr-threads/acme')).sort()).toEqual(['app', 'tools-app']);
});

test('--out: an existing directory, even empty, is refused and left as it was', async () => {
  const w = world([thread(2)]);
  const o = options({ rules });
  mkdirSync(o.out ?? '');
  writeFileSync(join(o.out ?? '', 'mine.txt'), 'keep');
  await expect(listThreads(w.gh, 7, o, w.write)).rejects.toThrow('exists: give a new path');
  expect(readdirSync(o.out ?? '')).toEqual(['mine.txt']);
  const empty = options({ rules });
  mkdirSync(empty.out ?? '');
  await expect(listThreads(w.gh, 7, empty, w.write)).rejects.toThrow('exists');
});

test('two splits into one --out: the second is refused, the first plan stays whole', async () => {
  const w = world([thread(2)]);
  const o = options({ rules, allowUnassigned: true });
  const [a, b] = await Promise.allSettled([
    listThreads(w.gh, 7, o, w.write),
    listThreads(w.gh, 7, o, w.write),
  ]);
  expect([a.status, b.status].sort()).toEqual(['fulfilled', 'rejected']);
  expect(readdirSync(o.out ?? '').sort()).toEqual([
    'conversation.json',
    'net.json',
    'unassigned.json',
  ]);
});

test('the printed bin/pr-reply line quotes its paths: a space or a quote stays one word', async () => {
  const w = world([thread(2)]);
  const base = options({ rules, allowUnassigned: true });
  const out = join(base.root, "review round's");
  await listThreads(w.gh, 7, { ...base, out }, w.write);
  const replies = `'${join(base.root, "review round'\\''s")}/replies'`;
  expect(w.out.join('')).toContain(
    `bin/pr-reply 7 --file ${replies} --expect '${join(base.root, "review round'\\''s")}'\n`,
  );
});

test('a resolved thread is filtered in the query: its body is never read', async () => {
  const w = world([thread(1)]);
  await listThreads(w.gh, 7, options(), w.write);
  const jq = (all: boolean) =>
    w.fake.calls
      .filter((c) => c.some((a) => a.includes('reviewThreads(')))
      .map((c) => c.at(-1) ?? '')
      .find((q) => q.includes(`select(${all} or (.isResolved | not))`));
  expect(jq(false)).toBeDefined();
  const v = world([thread(1)]);
  await listThreads(v.gh, 7, options({ all: true }), v.write);
  expect(
    v.fake.calls.some((c) => (c.at(-1) ?? '').includes('select(true or (.isResolved | not))')),
  ).toBe(true);
});

test("a reviewer's escape sequences and control characters are never printed raw", async () => {
  const w = world([thread(1, { body: 'evil \x1b]52;c;cHduZWQ=\x07title\x1b[2J\x08' })]);
  await listThreads(w.gh, 7, options(), w.write);
  const text = w.out.join('');
  expect(text).toContain('PRRT_1 docs/idea/x.md:1 - evil title\\x08\n');
  expect(text).not.toContain('\x1b');
});
