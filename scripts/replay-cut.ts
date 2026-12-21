// Cuts a replay (tests/e2e/replay_test.cpp, findings/tests.md DZ-5) out of a session in lol.db:
// the main agent's replies in order become the script, the first line typed becomes the ask.
// What is private is renamed (the repo's path, the home dir, the login), and the result must
// pass the public-tree rules before it is written: the replay is checked in.

import { Database } from 'bun:sqlite';
import { existsSync, writeFileSync } from 'node:fs';
import { homedir, userInfo } from 'node:os';
import { join } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { EXIT, main, red, refuse, usage } from './lib/exit';
import { localLoginWords, scanEntry } from './lib/public-tree';

export const HELP = `Usage: bun scripts/replay-cut.ts --session N --name NAME --why TEXT
                    [--db PATH] [--fixture calc] [--out tests/e2e/fixtures/replays]
  --session N  the session's id in lol.db (lol -r lists them)
  --name NAME  the replay's file name, without .json: [a-z0-9-]
  --why TEXT   the finding id and what broke, e.g. "NP2: elision broke signed thinking"
  --db PATH    default ~/.lol/lol.db
  --fixture F  tests/e2e/fixtures/<F> the run starts from (default calc)
  --out DIR    default tests/e2e/fixtures/replays

Writes <out>/<name>.json: the session's first user line as "ask", each assistant message as one
turn of "main" (text → say, thinking → think, tool calls with their arguments), and an "expect"
of exit 0. Add the starting files ("files", "branch") and the end it must reach by hand, run
the replay once and record the "bytes_sent" the failing test prints: its ceiling is 1.2× that.
Paths of the repo and the home dir become "." and "~", the login "user" where it names the
account (a path segment, before an @); a replay that still breaks a public-tree rule is not
written. A session with a second user message after a reply is refused: a replay sends one ask.
An existing <out>/<name>.json is never overwritten.

Exit codes: 0 written · 64 bad usage or the replay exists · 75 no such db or session, or two asks ·
1 it holds something private`;

export interface Row {
  readonly role: string;
  readonly content_json: string;
}

export interface Cut {
  readonly sessionId: number;
  readonly why: string;
  readonly fixture: string;
  readonly model: string;
  readonly rows: readonly Row[];
  /** Replaced, in order, by their stand-ins: a string everywhere, a RegExp where it matches. */
  readonly renames: ReadonlyArray<readonly [string | RegExp, string]>;
}

type Part = Record<string, unknown>;

// A row holds the whole message: {"role", "model", "provider", "usage", "parts": [...]}.
function parts(row: Row): Part[] {
  const parsed = JSON.parse(row.content_json) as { parts?: unknown };
  return Array.isArray(parsed.parts) ? (parsed.parts as Part[]) : [];
}

function rename(text: string, renames: Cut['renames']): string {
  let out = text;
  for (const [from, to] of renames) {
    if (typeof from !== 'string') out = out.replace(from, to);
    else if (from !== '') out = out.split(from).join(to);
  }
  return out;
}

/** Every string inside `value`, renamed. */
function renamed(value: unknown, renames: Cut['renames']): unknown {
  if (typeof value === 'string') return rename(value, renames);
  if (Array.isArray(value)) return value.map((v) => renamed(v, renames));
  if (value !== null && typeof value === 'object') {
    return Object.fromEntries(
      Object.entries(value).map(([k, v]) => [k, renamed(v, renames)] as const),
    );
  }
  return value;
}

/** The replay of a session's rows, as replay_test.cpp reads it. */
export function cut(c: Cut): Record<string, unknown> {
  const ask = c.rows
    .filter((r) => r.role === 'user')
    .flatMap(parts)
    .find((p) => p['type'] === 'text' && typeof p['text'] === 'string');
  if (ask === undefined) throw refuse(`session ${c.sessionId}: no line typed by the user`);
  // replay_test.cpp sends one ask (lol -p): replies to a later one would be served to a run that
  // never asked it. The store cannot tell a typed line from one lol wrote (a judge nudge, mail),
  // so any later one refuses.
  const replied = c.rows.findIndex((r) => r.role === 'assistant');
  const later = c.rows.findIndex(
    (r, i) =>
      replied >= 0 &&
      i > replied &&
      r.role === 'user' &&
      parts(r).some((p) => p['type'] === 'text'),
  );
  if (later >= 0)
    throw refuse(
      `session ${c.sessionId}: a second user message (row ${later + 1}) after a reply; a replay sends one ask: cut a session of one ask`,
    );
  const main: Part[][] = [];
  for (const row of c.rows) {
    if (row.role !== 'assistant') continue;
    const turn: Part[] = [];
    for (const p of parts(row)) {
      if (p['type'] === 'text' && p['text'] !== '') turn.push({ say: p['text'] });
      if (p['type'] === 'thinking') turn.push({ think: p['text'] ?? '' });
      if (p['type'] === 'tool_call') {
        turn.push({ call: p['name'], id: p['id'], input: p['args'] ?? {} });
      }
    }
    if (turn.length > 0) main.push(turn);
  }
  if (main.length === 0) throw refuse(`session ${c.sessionId}: no reply of the model`);
  const replay: Record<string, unknown> = {
    why: c.why,
    fixture: c.fixture,
    ...(c.model !== '' ? { model: c.model.slice(c.model.indexOf('/') + 1) } : {}),
    ask: ask['text'],
    main,
    expect: { exit: 0 },
  };
  return renamed(replay, c.renames) as Record<string, unknown>;
}

/**
 * The stand-ins for what is private: paths longest first, so a repo inside the home goes first;
 * then the login, only where it names the account (a path segment, the name before an @), never
 * a word of a command (`cat latin.txt` for the login cat). One left elsewhere is the
 * public-tree scan's to refuse.
 */
export function renames(
  repoRoot: string,
  cwd: string,
  home: string,
  login: string,
): Array<[string | RegExp, string]> {
  const paths: Array<[string, string]> = [
    [repoRoot, '.'],
    [cwd, '.'],
    [home, '~'],
  ];
  const pairs: Array<[string | RegExp, string]> = paths
    .filter(([from]) => from !== '')
    .sort((a, b) => b[0].length - a[0].length);
  if (login.length >= 3) {
    const l = login.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
    const edge = '[A-Za-z0-9_.-]';
    pairs.push([new RegExp(`(?<=/)${l}(?!${edge})|(?<!${edge})${l}(?=@)`, 'g'), 'user']);
  }
  return pairs;
}

interface Options {
  readonly session: number;
  readonly name: string;
  readonly why: string;
  readonly db: string;
  readonly fixture: string;
  readonly out: string;
}

export function options(argv: readonly string[]): Options | undefined {
  const args = parseArgs(argv);
  if (args.flags.has('help')) return undefined;
  onlyFlags(args, ['session', 'name', 'why', 'db', 'fixture', 'out']);
  if (args.positional.length > 0) throw usage(`unexpected argument ${args.positional[0]}`);
  const session = flagString(args, 'session') ?? '';
  if (!/^\d+$/.test(session)) throw usage('--session needs the session id, a whole number');
  const name = flagString(args, 'name') ?? '';
  if (!/^[a-z0-9][a-z0-9-]*$/.test(name)) throw usage('--name is [a-z0-9-], e.g. np2-elided-read');
  const why = flagString(args, 'why') ?? '';
  if (why === '') throw usage('--why says which finding and what broke');
  return {
    session: Number(session),
    name,
    why,
    db: flagString(args, 'db') ?? join(homedir(), '.lol', 'lol.db'),
    fixture: flagString(args, 'fixture') ?? 'calc',
    out: flagString(args, 'out') ?? join('tests', 'e2e', 'fixtures', 'replays'),
  };
}

/** Reads the session, cuts it, checks it; the path written. */
export function write(o: Options, env: Readonly<Record<string, string | undefined>>): string {
  if (!existsSync(o.db)) throw refuse(`no lol.db at ${o.db}: pass --db`);
  const db = new Database(o.db, { readonly: true });
  try {
    const session = db
      .query<{ cwd: string; repo_root: string; model: string }, [number]>(
        'SELECT cwd, repo_root, model FROM sessions WHERE id = ?',
      )
      .get(o.session);
    if (session === null) throw refuse(`no session ${o.session} in ${o.db}`);
    const rows = db
      .query<Row, [number]>(
        'SELECT role, content_json FROM messages WHERE session_id = ? ORDER BY seq',
      )
      .all(o.session);
    let login = '';
    try {
      login = env['USER'] ?? userInfo().username;
    } catch {
      login = ''; // no passwd entry: no name to rename
    }
    const replay = cut({
      sessionId: o.session,
      why: o.why,
      fixture: o.fixture,
      model: session.model,
      rows,
      renames: renames(session.repo_root, session.cwd, homedir(), login),
    });
    const path = join(o.out, `${o.name}.json`);
    const text = `${JSON.stringify(replay, null, 2)}\n`;
    const findings = scanEntry({ path, content: text }, localLoginWords(env));
    if (findings.length > 0) {
      throw red(`not written, it still holds something private:\n${findings.join('\n')}`);
    }
    try {
      // Exclusive: the replay's hand-written files and expectations are never overwritten.
      writeFileSync(path, text, { flag: 'wx' });
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code === 'EEXIST')
        throw usage(`${path} already exists: pick another --name, or delete it first`);
      throw error;
    }
    return path;
  } finally {
    db.close();
  }
}

if (import.meta.main) {
  await main(async () => {
    const o = options(process.argv.slice(2));
    if (o === undefined) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const path = write(o, process.env);
    process.stdout.write(
      `replay-cut: wrote ${path}; add its files and expectations, then record bytes_sent\n`,
    );
    return EXIT.ok;
  });
}
