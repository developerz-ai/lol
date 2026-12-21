// scripts/replay-cut.ts: a session in a lol.db becomes a replay, with what is private renamed,
// or is refused.

import { Database } from 'bun:sqlite';
import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { ScriptExit } from './lib/exit';
import { cut, options, renames, write } from './replay-cut';

let dir = '';

beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'replay-cut-'));
});

afterEach(() => {
  rmSync(dir, { recursive: true, force: true });
});

const REPO = '/work/acme-app';

function seed(rows: Array<[string, unknown[]]>): string {
  const path = join(dir, 'lol.db');
  const db = new Database(path);
  db.run('CREATE TABLE sessions (id INTEGER PRIMARY KEY, cwd TEXT, repo_root TEXT, model TEXT)');
  db.run(
    'CREATE TABLE messages (id INTEGER PRIMARY KEY, session_id INTEGER, seq INTEGER, role TEXT, content_json TEXT)',
  );
  db.run('INSERT INTO sessions VALUES (1, ?, ?, ?)', [REPO, REPO, 'env.anthropic/claude-opus-5-5']);
  rows.forEach(([role, parts], seq) => {
    db.run('INSERT INTO messages (session_id, seq, role, content_json) VALUES (1, ?, ?, ?)', [
      seq,
      role,
      JSON.stringify({ role, parts }),
    ]);
  });
  db.close();
  return path;
}

/** The options of argv, which must parse. */
function opts(args: readonly string[]): ReturnType<typeof options> & object {
  const o = options(args);
  if (o === undefined) throw new Error('options: help');
  return o;
}

const argv = (db: string): string[] => [
  '--session',
  '1',
  '--name',
  'np2-x',
  '--why',
  'NP2: thinking',
  '--db',
  db,
  '--out',
  dir,
];

test('refuses a db or a session that is not there, and bad usage', () => {
  expect(() => write(opts(argv(join(dir, 'none.db'))), {})).toThrow(/no lol.db/);
  const seeded = argv(seed([]));
  expect(() => write(opts(['--session', '7', ...seeded.slice(2)]), {})).toThrow(/no session 7/);
  expect(() => options(['--session', 'x', '--name', 'a', '--why', 'b'])).toThrow(ScriptExit);
  expect(() => options(['--session', '1', '--name', 'A B', '--why', 'b'])).toThrow(/--name/);
  expect(() => options(['--session', '1', '--name', 'a'])).toThrow(/--why/);
  expect(options(['-h'])).toBeUndefined();
});

test('a session without a typed line or a reply is no replay', () => {
  expect(() =>
    cut({ sessionId: 1, why: 'w', fixture: 'calc', model: '', rows: [], renames: [] }),
  ).toThrow(/no line typed/);
  expect(() =>
    cut({
      sessionId: 1,
      why: 'w',
      fixture: 'calc',
      model: '',
      rows: [
        { role: 'user', content_json: '{"role":"user","parts":[{"type":"text","text":"go"}]}' },
      ],
      renames: [],
    }),
  ).toThrow(/no reply/);
});

test('refuses to write a replay that still holds something private', () => {
  const db = seed([
    [
      'user',
      [
        {
          type: 'text',
          text: `mail jane.roe${'@'}acme-corp.com the log` /* assembled: this file must pass the rule */,
        },
      ],
    ],
    ['assistant', [{ type: 'text', text: 'Sent.' }]],
  ]);
  expect(() => write(opts(argv(db)), {})).toThrow(/email address/);
});

test('cuts the ask and every reply, renames the repo, keeps thinking and calls', () => {
  const db = seed([
    ['user', [{ type: 'text', text: `fix ${REPO}/calc.sh` }]],
    [
      'assistant',
      [
        { type: 'thinking', text: 'read it', signature: 'sig' },
        { type: 'tool_call', id: 't1', name: 'read', args: { path: `${REPO}/calc.sh` } },
      ],
    ],
    ['tool', [{ type: 'tool_result', call_id: 't1', content: 'x', is_error: false }]],
    ['assistant', [{ type: 'text', text: 'Done.' }]],
  ]);
  const path = write(opts(argv(db)), { USER: 'runner' });
  const replay = JSON.parse(readFileSync(path, 'utf8'));
  expect(replay).toEqual({
    why: 'NP2: thinking',
    fixture: 'calc',
    model: 'claude-opus-5-5',
    ask: 'fix ./calc.sh',
    main: [
      [{ think: 'read it' }, { call: 'read', id: 't1', input: { path: './calc.sh' } }],
      [{ say: 'Done.' }],
    ],
    expect: { exit: 0 },
  });
});

test('renames the longest path first, and a login of three letters or more', () => {
  expect(renames('/srv/jo/app', '/srv/jo/app/sub', '/srv/jo', 'jo')).toEqual([
    ['/srv/jo/app/sub', '.'],
    ['/srv/jo/app', '.'],
    ['/srv/jo', '~'],
  ]);
  expect(renames('', '', '/h', 'alice').map(([from]) => String(from))).toEqual([
    '/h',
    '/(?<=\\/)alice(?![A-Za-z0-9_.-])|(?<![A-Za-z0-9_.-])alice(?=@)/g',
  ]);
});

test('the login is renamed where it names the account, never inside a command', () => {
  const [from, to] =
    renames('', '', '/h', 'cat').find(([f]) => typeof f !== 'string') ?? (['', ''] as const);
  const login = {
    sessionId: 1,
    why: 'w',
    fixture: 'calc',
    model: '',
    renames: [[from, to]] as const,
  };
  const replay = cut({
    ...login,
    rows: [
      { role: 'user', content_json: '{"parts":[{"type":"text","text":"cat latin.txt"}]}' },
      {
        role: 'assistant',
        content_json: '{"parts":[{"type":"text","text":"/srv/cat/x and cat@box, cat latin.txt"}]}',
      },
    ],
  });
  expect(replay['ask']).toBe('cat latin.txt');
  expect(replay['main']).toEqual([[{ say: '/srv/user/x and user@box, cat latin.txt' }]]);
});

test('a session with a second ask after a reply is refused: the replay sends one ask', () => {
  const text = (role: string, t: string) => ({
    role,
    content_json: JSON.stringify({ parts: [{ type: 'text', text: t }] }),
  });
  expect(() =>
    cut({
      sessionId: 3,
      why: 'w',
      fixture: 'calc',
      model: '',
      rows: [
        text('user', 'one'),
        text('assistant', 'a'),
        text('user', 'two'),
        text('assistant', 'b'),
      ],
      renames: [],
    }),
  ).toThrow(/session 3: a second user message/);
});

test('an existing replay is never overwritten: its hand-written setup would be lost', () => {
  const db = seed([
    ['user', [{ type: 'text', text: 'go' }]],
    ['assistant', [{ type: 'text', text: 'Done.' }]],
  ]);
  const path = write(opts(argv(db)), { USER: 'runner' });
  writeFileSync(path, '{"edited": true}\n');
  expect(() => write(opts(argv(db)), { USER: 'runner' })).toThrow(/already exists/);
  expect(readFileSync(path, 'utf8')).toBe('{"edited": true}\n');
});
