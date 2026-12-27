// The probe on a box, and what it says. The script is in scripts/probe.sh.
import type { Problem, Proc, SessionKind, SessionState, Vitals } from '@web/protocol';
import { makeBudget } from './bounds';
import { makeLines } from './lines';
import type { State } from './read';
import { type Fields, fields, list, MAX_PATH, number, parse, readState, short, text } from './read';
import common from './scripts/common.sh' with { type: 'text' };
import awk from './scripts/probe.awk' with { type: 'text' };
import script from './scripts/probe.sh' with { type: 'text' };
import type { Line, Pipe } from './ssh/line';

/** What the relay wrote into a session's directory when it made it. */
export interface Meta {
  readonly v: 1;
  readonly kind: SessionKind;
  readonly dir: string;
  /** The session it stands beside, as it is named on the box. */
  readonly beside: string | null;
  /** The start of the first line, to show until lol says its goal. */
  readonly goal: string | null;
  readonly model: string | null;
  readonly created: number;
}

export interface SeenSession {
  readonly t: 'session';
  readonly id: string;
  readonly queued: boolean;
  readonly live: boolean;
  /** Of the process that ended, `null` while it runs or when it was killed. */
  readonly code: number | null;
  /** How often it was started again by itself. */
  readonly tries: number;
  /** The user left lol; it did not just die. */
  readonly bye: boolean;
  readonly meta: Meta;
  readonly state: State | null;
  /** Why it never got to work, as lol or the shell said it. */
  readonly said: string | null;
}

/** Of a shell that lives. */
export interface Front {
  /** The folder it is in, `null` when it is another user's by now. */
  readonly dir: string | null;
  /** The program that has its terminal, `null` at its prompt. */
  readonly runs: string | null;
}

export interface Other {
  readonly name: string;
  readonly path: string;
  readonly cmd: string;
  /** Of a lol in it, `null` when there is none. */
  readonly says: SessionState | null;
  /** When it began, in ms: tmux tells the second, the rest is its number there. */
  readonly began: number;
}

export type Seen =
  | { readonly t: 'home'; readonly home: string }
  | { readonly t: 'ready' }
  | { readonly t: 'vitals'; readonly up: number; readonly vitals: Omit<Vitals, 'at'> }
  /** `capped`: it was at the ceiling of its own cgroup, and the server has memory left. */
  | { readonly t: 'oom'; readonly name: string; readonly capped: boolean | null }
  | { readonly t: 'others'; readonly list: readonly Other[] }
  | { readonly t: 'gone'; readonly id: string }
  | ({ readonly t: 'front'; readonly id: string } & Front)
  /** What the lol says that somebody runs in this shell. */
  | { readonly t: 'says'; readonly id: string; readonly says: SessionState }
  | SeenSession;

/** A session with a long goal and its questions is some ten KB; a line over this is none of ours. */
const MAX_LINE = 128 * 1024;
/** Two hundred sessions at the start, then a few changes a second. */
const BYTES = { atOnce: 4 * 1024 * 1024, aSecond: 64 * 1024 };
const LINES = { atOnce: 2000, aSecond: 50 };
const MAX_OTHERS = 100;
const [NAME, WORDS] = [300, 4000];
const MAX_TOP = 5;

/** Why a server is let go that does not stop talking. */
export const TOO_LOUD: Problem = {
  code: 'too_loud',
  message:
    'This server sends far more than its sessions can explain, so the relay hung up. It tries again later.',
};

/** And one that says nothing any more. */
export const SILENT: Problem = {
  code: 'silent',
  message: 'The server is there, but nothing on it answers any more.',
  fix: 'It may be out of memory, or one of its disks hangs. The relay tries again by itself.',
};

const ID = /^[a-z0-9]{1,40}$/;

const SAID: ReadonlySet<string> = new Set<SessionState>([
  ...(['idle', 'working', 'asking', 'paused', 'parked', 'done', 'blocked', 'stopped'] as const),
]);
const stateIn = (value: unknown): SessionState | null =>
  typeof value === 'string' && SAID.has(value) ? (value as SessionState) : null;

export const readMeta = (value: unknown): Meta | null => {
  const raw = fields(value);
  const dir = text(raw?.dir);
  if (raw === null || dir === null || dir.length > MAX_PATH) return null;
  return {
    v: 1,
    kind: raw.kind === 'shell' ? 'shell' : 'lol',
    dir,
    beside: short(raw.beside, NAME),
    goal: short(raw.goal, WORDS),
    model: short(raw.model, NAME),
    created: number(raw.created),
  };
};

const meter = (value: unknown) => {
  const [used, total] = list(value);
  return { used: number(used), total: number(total) };
};

const readProc = (value: unknown): readonly Proc[] => {
  const proc = fields(value);
  const name = short(proc?.name, NAME);
  return proc === null || name === null
    ? []
    : [{ pid: number(proc.pid), name, cpu: number(proc.cpu), mem: number(proc.mem) }];
};

const readVitals = (raw: Fields): Seen => {
  const [one, five, fifteen] = list(raw.load);
  const [rx, tx] = list(raw.net);
  return {
    t: 'vitals',
    up: number(raw.up),
    vitals: {
      cpu: Math.min(100, Math.max(0, number(raw.cpu))),
      load: [number(one), number(five), number(fifteen)],
      mem: meter(raw.mem),
      swap: meter(raw.swap),
      disk: meter(raw.disk),
      net: { rx: number(rx), tx: number(tx) },
      top: list(raw.top).slice(0, MAX_TOP).flatMap(readProc),
    },
  };
};

const readOther = (value: unknown): readonly Other[] => {
  const raw = fields(value);
  const name = text(raw?.name);
  return raw === null || name === null || name === '' || name.length > NAME
    ? []
    : [
        {
          name,
          path: short(raw.path, MAX_PATH) ?? '',
          cmd: short(raw.cmd, NAME) ?? '',
          says: stateIn(raw.says),
          began: number(raw.began),
        },
      ];
};

/** `null` for a line that says nothing we know. */
export const readSeen = (line: string): Seen | null => {
  const raw = parse(line);
  const id = text(raw?.id) ?? '';
  switch (raw?.t) {
    case 'home':
      return { t: 'home', home: short(raw.home, MAX_PATH) ?? '/' };
    case 'ready':
      return { t: 'ready' };
    case 'vitals':
      return readVitals(raw);
    case 'oom':
      return {
        t: 'oom',
        name: short(raw.name, NAME) ?? '',
        capped: typeof raw.capped === 'boolean' ? raw.capped : null,
      };
    case 'others':
      return { t: 'others', list: list(raw.list).slice(0, MAX_OTHERS).flatMap(readOther) };
    case 'gone':
      return ID.test(id) ? { t: 'gone', id } : null;
    case 'front':
      return ID.test(id)
        ? { t: 'front', id, dir: short(raw.dir, MAX_PATH) || null, runs: short(raw.runs, NAME) }
        : null;
    case 'says': {
      const says = stateIn(raw.says);
      return ID.test(id) && says !== null ? { t: 'says', id, says } : null;
    }
    case 'session': {
      const meta = readMeta(raw.meta);
      if (meta === null || !ID.test(id)) return null;
      const last = short(raw.last, WORDS)?.trim();
      return {
        t: 'session',
        id,
        queued: raw.queued === true,
        live: raw.live === true,
        code: typeof raw.code === 'number' ? raw.code : null,
        tries: number(raw.tries),
        bye: raw.bye === true,
        meta,
        state: readState(raw.state),
        said: short(fields(raw.said)?.text, WORDS) ?? (last ? last : null),
      };
    }
    default:
      return null;
  }
};

export interface Probe {
  /** Vitals every 2 s, or every 30 s. */
  fast(on: boolean): void;
  /** Looks at the sessions at once: something was just done there. */
  now(): void;
  /** At everything. */
  all(): void;
  close(): void;
}

export const startProbe = async (
  line: Line,
  /** With the bytes it was told in. */
  seen: (what: Seen, size: number) => void,
  ended: () => void,
  /** It said more than it may, and is not heard any more: the caller hangs up. */
  tooLoud: () => void,
): Promise<Probe> => {
  const lines = makeLines(MAX_LINE);
  const [size, count] = [
    makeBudget(BYTES.atOnce, BYTES.aSecond),
    makeBudget(LINES.atOnce, LINES.aSecond),
  ];
  let over = false;
  const pipe: Pipe = await line.pipe(common + script, [awk], {
    data: (bytes) => {
      if (over) return;
      // Counted before anything is parsed.
      const fed = lines.feed(bytes).lines;
      if (size.take(bytes.length) > 0 || count.take(fed.length) > 0) {
        over = true;
        return tooLoud();
      }
      for (const each of fed) {
        const what = readSeen(each);
        if (what !== null) seen(what, each.length);
      }
    },
    end: ended,
  });
  return {
    fast: (on) => pipe.send(on ? 'fast' : 'slow'),
    now: () => pipe.send('now'),
    all: () => pipe.send('all'),
    close: () => pipe.close(),
  };
};
