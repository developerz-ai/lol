import { describe, expect, test } from 'bun:test';
import type { ScriptExit } from './exit';
import type { RawItem } from './gh';
import {
  CONVERSATION,
  type Entry,
  openEntries,
  parseRules,
  severity,
  splitEntries,
  stripHtmlComments,
  title,
  UNASSIGNED,
} from './threads';

describe('severity', () => {
  test('a bold header names it, with or without a marker before it', () => {
    expect(severity('🚫 **critical · security** An own PR…')).toBe('critical');
    expect(severity('**major · bug** If the read fails…')).toBe('major');
    expect(severity('**Minor · style** x')).toBe('minor');
    expect(severity('⚠️ **nit** spacing')).toBe('nit');
  });

  test('a 🚫 without a header is critical; anything else is "-"', () => {
    expect(severity('🚫 This deletes the only copy.')).toBe('critical');
    expect(severity('Looks fine, but why a map here?')).toBe('-');
    expect(severity('**important** not a level')).toBe('-');
    expect(severity('')).toBe('-');
  });

  test('a leading HTML comment does not hide the header', () => {
    expect(severity('<!-- dz-finding:1 -->\n**major · bug** x')).toBe('major');
  });
});

test('the title is the first line, its header kept as words', () => {
  expect(title('🚫 **critical · bug** If `gh repo create` fails\n\nmore')).toBe(
    'bug: If `gh repo create` fails',
  );
  expect(title('**nit** spacing')).toBe('spacing');
  expect(title('**Verdict: Changes requested.**')).toBe('Verdict: Changes requested.');
  expect(title('\n  plain question?  \nsecond')).toBe('plain question?');
});

test('HTML comments are stripped from a body, across lines', () => {
  expect(stripHtmlComments('Fix it.\n\n<!-- dz-finding:1 -->\n<!-- a\nb -->')).toBe('Fix it.');
});

const raw = (over: Partial<RawItem> & Pick<RawItem, 'kind' | 'id'>): RawItem => ({
  path: '',
  line: null,
  resolved: false,
  body: '**major · bug** x',
  author: 'bot',
  isBot: true,
  lastAuthor: 'bot',
  at: '2026-12-10T00:00:00Z',
  ...over,
});

describe('openEntries', () => {
  const items: RawItem[] = [
    raw({ kind: 'thread', id: 'T1', path: 'a.cpp', line: 3 }),
    raw({ kind: 'thread', id: 'T2', path: 'b.cpp', line: 1, lastAuthor: 'me' }),
    raw({ kind: 'thread', id: 'T3', path: 'c.cpp', line: 1, resolved: true }),
    // A question in the conversation, before and after our last conversation comment.
    raw({ kind: 'comment', id: 'IC_old', body: 'why?', author: 'ann', isBot: false }),
    raw({
      kind: 'comment',
      id: 'IC_new',
      body: 'and this?',
      author: 'ann',
      isBot: false,
      at: '2026-12-12T00:00:00Z',
    }),
    raw({ kind: 'comment', id: 'IC_me', body: 'done', author: 'me', at: '2026-12-11T00:00:00Z' }),
    // A review summary edited after our last word, and one with only a marker in its body.
    raw({
      kind: 'review',
      id: 'PRR_sum',
      body: '<!-- x -->\nChanges requested',
      at: '2026-12-13T00:00:00Z',
    }),
    raw({ kind: 'review', id: 'PRR_empty', body: '<!-- dz-reviewed-head: abc -->' }),
    raw({ kind: 'review', id: 'PRR_me', body: '', author: 'me', at: '2026-12-12T12:00:00Z' }),
  ];

  test('open threads, and what someone else wrote after our last word', () => {
    const open = openEntries(items, 'me', false);
    expect(open.map((e) => e.thread)).toEqual(['T1', 'T2', 'IC_new', 'PRR_sum']);
    expect(open.find((e) => e.thread === 'T2')?.last_is_ours).toBe(true);
    expect(open.find((e) => e.thread === 'PRR_sum')?.body).toBe('Changes requested');
  });

  test('--all keeps the resolved and the answered, never our own or an empty body', () => {
    const every = openEntries(items, 'me', true).map((e) => e.thread);
    expect(every).toEqual(['T1', 'T2', 'T3', 'IC_old', 'IC_new', 'PRR_sum']);
  });

  test('a review is answered by any later review of ours, a thread reply included', () => {
    const later = raw({
      kind: 'review',
      id: 'PRR_me2',
      body: '',
      author: 'me',
      at: '2026-12-14T00:00:00Z',
    });
    expect(openEntries([...items, later], 'me', false).map((e) => e.thread)).not.toContain(
      'PRR_sum',
    );
  });
});

describe('rules', () => {
  const code = (text: string): number => {
    try {
      parseRules(text);
    } catch (e) {
      return (e as ScriptExit).code;
    }
    return 0;
  };

  test('a malformed rules file is a usage error', () => {
    expect(code('nope')).toBe(64);
    expect(code('[]')).toBe(64);
    expect(code('[{"owner":"a b","paths":["x"]}]')).toBe(64);
    expect(code('[{"owner":"net","paths":[]}]')).toBe(64);
    expect(code('[{"owner":"unassigned","paths":["x"]}]')).toBe(64);
    expect(code('[{"owner":"conversation","paths":["x"]}]')).toBe(64);
    expect(code('[{"owner":"net","paths":["src/lol/net/**"]}]')).toBe(0);
  });

  const entry = (thread: string, path: string, kind: Entry['kind'] = 'thread'): Entry => ({
    kind,
    thread,
    path,
    line: 1,
    severity: '-',
    title: '',
    body: '',
    author: 'bot',
    is_bot: true,
    last_is_ours: false,
  });

  test('first match wins; no match is unassigned; comments go to the conversation', () => {
    const rules = parseRules(
      JSON.stringify([
        { owner: 'net', paths: ['src/lol/net/**', 'tests/net_*'] },
        { owner: 'all-src', paths: ['src/**'] },
        { owner: 'idle', paths: ['site/**'] },
      ]),
    );
    const split = splitEntries(
      [
        entry('T1', 'src/lol/net/http.cpp'),
        entry('T2', 'src/lol/app/x.cpp'),
        entry('T3', 'tests/net_test.cpp'),
        entry('T4', 'docs/idea/12-architecture.md'),
        entry('IC_1', '', 'comment'),
      ],
      rules,
    );
    const ids = (owner: string) => split.get(owner)?.map((e) => e.thread);
    expect(ids('net')).toEqual(['T1', 'T3']);
    expect(ids('all-src')).toEqual(['T2']);
    expect(ids('idle')).toEqual([]);
    expect(ids(UNASSIGNED)).toEqual(['T4']);
    expect(ids(CONVERSATION)).toEqual(['IC_1']);
  });
});
