// What a call did, for a reader who does not know the tools: "read 6 files, ran the tests".
// Facts only, no words of a language: the view has those.
import type { ToolCall } from './blocks';

/** What kind of thing was done. Each has its words under `session.did` and `session.does`. */
export type Deed =
  | 'read'
  | 'search'
  | 'edit'
  | 'test'
  | 'check'
  | 'build'
  | 'git'
  | 'run'
  | 'web'
  | 'agent'
  | 'pr'
  | 'prOpen'
  | 'prMerge'
  | 'list'
  | 'mail'
  | 'skill'
  | 'other';

export interface Done {
  readonly deed: Deed;
  /** Files for `read` and `edit`, calls for the rest. */
  readonly count: number;
}

const TOOLS: Readonly<Record<string, Deed>> = {
  read: 'read',
  grep: 'search',
  glob: 'search',
  edit: 'edit',
  write: 'edit',
  web: 'web',
  task: 'agent',
  pr: 'pr',
  todo: 'list',
  done_when: 'list',
  send: 'mail',
  skill: 'skill',
};

/** The first that fits. A gate often runs tests and lint: it is a check then. */
const COMMANDS: readonly (readonly [Deed, RegExp])[] = [
  ['git', /^(git|gh)\b/],
  ['search', /^(rg|grep|find|ls|fd|tree|wc)\b/],
  ['read', /^(cat|head|tail|sed -n|jq|less)\b/],
  [
    'check',
    /\b(lint|clippy|biome|eslint|prettier|ruff|tsc|mypy|verify|typecheck|bin\/check|tidy)\b/,
  ],
  [
    'test',
    /\b(tests?|ctest|pytest|jest|vitest|rspec|playwright|phpunit|junit)\b|\b(bin\/test|npm t)\b/,
  ],
  ['build', /\b(make|cmake|ninja|build|compile|gradle|mvn|docker build)\b/],
];

const text = (value: unknown): string => (typeof value === 'string' ? value : '');
const texts = (value: unknown): readonly string[] =>
  Array.isArray(value) ? value.filter((each) => typeof each === 'string') : [];

/** The command itself, without where it runs and what only guards it. */
export const bare = (command: string): string => {
  let left = command.trim();
  for (;;) {
    const next = left
      .replace(/^cd\s+("[^"]*"|'[^']*'|\S+)\s*(&&|;|\n)\s*/, '')
      .replace(/^(\w+=("[^"]*"|'[^']*'|\S*)\s+)+/, '')
      .replace(/^(heavy|sudo|nice|time|exec)\s+/, '')
      .replace(/^timeout\s+\S+\s+/, '');
    if (next === left) return left;
    left = next;
  }
};

export const deedOf = (call: Pick<ToolCall, 'name' | 'args'>): Deed => {
  if (call.name === 'pr_write') {
    if (call.args.action === 'create') return 'prOpen';
    return call.args.action === 'merge' ? 'prMerge' : 'pr';
  }
  if (call.name !== 'bash') return TOOLS[call.name] ?? 'other';
  const command = bare(text(call.args.command));
  return COMMANDS.find(([, words]) => words.test(command))?.[0] ?? 'run';
};

/** A path as one says it: from the session's directory on, and of one elsewhere its last parts. */
export const short = (path: string, dir: string): string => {
  if (dir !== '' && path.startsWith(`${dir}/`)) return path.slice(dir.length + 1);
  const parts = path.split('/');
  return path.startsWith('/') && parts.length > 5 ? `…/${parts.slice(-3).join('/')}` : path;
};

const first = (value: string): string => value.split('\n', 1)[0] ?? '';

/** What it was done to: a path, a command, a question. */
export const subjectOf = (call: Pick<ToolCall, 'name' | 'args'>, dir: string): string => {
  const { args } = call;
  switch (call.name) {
    case 'bash':
      return first(bare(text(args.command)));
    case 'read':
    case 'write':
    case 'edit':
      return short(text(args.path) || text(args.paths) || text(args.diff), dir);
    case 'grep':
    case 'glob':
      return text(args.pattern) || text(args.def) || text(args.refs);
    case 'web':
      return [...texts(args.urls), ...texts(args.queries)].join(', ');
    case 'task':
      return first(text(args.prompt) || text(args.topic) || text(args.role));
    case 'send':
      return [text(args.to), first(text(args.text))].filter((each) => each !== '').join(': ');
    case 'pr':
    case 'pr_write':
      return typeof args.pr === 'number' ? `#${args.pr}` : text(args.title);
    case 'skill':
      return text(args.name);
    default: {
      const said = Object.values(args).find((each) => typeof each === 'string' && each !== '');
      return first(text(said)) || call.name;
    }
  }
};

/** `exit=2 (812 ms)`: the code and the time of a command. */
const exitOf = (summary: string): { readonly code: number; readonly ms: number | null } | null => {
  const found = /^exit=(\d+)(?: \((\d+) ms\))?/.exec(summary);
  if (found === null) return null;
  return { code: Number(found[1]), ms: found[2] === undefined ? null : Number(found[2]) };
};

/** A search that finds nothing ends with 1 and is no failure. */
const QUIET = /^(rg|grep|diff|git diff|test|\[|which|command -v|pgrep|ls)\b/;

/** It did not do what it was called for. */
export const wentWrong = (call: ToolCall): boolean => {
  if (call.state === 'failed') return true;
  if (call.state !== 'ok' || call.name !== 'bash') return false;
  const exit = exitOf(call.summary);
  if (exit === null || exit.code === 0) return false;
  return !(exit.code === 1 && QUIET.test(bare(text(call.args.command))));
};

export interface Outcome {
  /** Exit code of a command that failed. */
  readonly exit: number | null;
  /** Lines added and removed. */
  readonly lines: readonly [number, number] | null;
  /** How long it took, where that says something. */
  readonly seconds: number | null;
  /** What it said, where it failed without a code. */
  readonly said: string;
}

/** From here on the time a call took is worth a word. */
const LONG_MS = 3000;

export const outcomeOf = (call: ToolCall): Outcome => {
  const exit = call.name === 'bash' ? exitOf(call.summary) : null;
  const lines = /\+(\d+) [−-](\d+)/.exec(call.name === 'edit' ? call.summary : '');
  const ms = exit?.ms ?? (call.endedAt === null ? null : call.endedAt - call.at);
  return {
    exit: exit === null || exit.code === 0 ? null : exit.code,
    lines: lines === null ? null : [Number(lines[1]), Number(lines[2])],
    seconds: ms === null || ms < LONG_MS ? null : Math.round(ms / 1000),
    said: wentWrong(call) && exit === null ? call.summary : '',
  };
};

/** Kept for the line only when there is nothing else to say. */
const MINOR: readonly Deed[] = ['list', 'mail', 'skill'];

/** A burst in a few words: each kind once, in the order it came first. */
export const sumUp = (calls: readonly ToolCall[]): readonly Done[] => {
  const counts = new Map<Deed, Set<string>>();
  for (const call of calls) {
    const deed = deedOf(call);
    const seen = counts.get(deed) ?? new Set();
    // Six reads of one file are one file read.
    const one = (deed === 'read' || deed === 'edit') && call.name !== 'bash';
    seen.add(one ? subjectOf(call, '') : call.key);
    counts.set(deed, seen);
  }
  const all = [...counts].map(([deed, seen]) => ({ deed, count: seen.size }));
  const major = all.filter(({ deed }) => !MINOR.includes(deed));
  return major.length > 0 ? major : all;
};

export type Line = {
  readonly sign: ' ' | '+' | '-';
  readonly text: string;
};

/** What an opened call shows beyond its line. */
export type Detail =
  | { readonly is: 'command'; readonly text: string }
  | { readonly is: 'change'; readonly lines: readonly Line[] }
  | { readonly is: 'fields'; readonly fields: readonly (readonly [string, string])[] };

const signed = (value: unknown, sign: '+' | '-'): readonly Line[] =>
  text(value) === ''
    ? []
    : text(value)
        .split('\n')
        .map((line) => ({ sign, text: line }));

export const detailOf = (call: Pick<ToolCall, 'name' | 'args'>): Detail => {
  const { args } = call;
  if (call.name === 'bash') return { is: 'command', text: text(args.command) };
  if (call.name === 'write') return { is: 'change', lines: signed(args.content, '+') };
  if (call.name === 'edit' && Array.isArray(args.edits)) {
    const lines = args.edits.flatMap((edit: { old?: unknown; new?: unknown } | null) => [
      ...signed(edit?.old, '-'),
      ...signed(edit?.new, '+'),
    ]);
    return { is: 'change', lines };
  }
  return {
    is: 'fields',
    fields: Object.entries(args).map(([name, value]) => [
      name,
      typeof value === 'string' ? value : JSON.stringify(value),
    ]),
  };
};
