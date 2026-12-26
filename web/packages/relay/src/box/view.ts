// What the page shows of a session, out of what the probe has seen of it.
import { percentOf, type Session } from '@web/protocol';
import type { Front, Other, SeenSession } from './probe';

/** `org/repo` and what is under it for `~/workspace/org/repo`, else the path from home. */
export const nameOf = (dir: string, home: string): string => {
  if (dir === home) return '~';
  const root = home === '/' ? '/' : `${home}/`;
  if (!dir.startsWith(root)) return dir;
  const inside = dir.slice(root.length);
  const parts = inside.split('/');
  return parts[0] === 'workspace' && parts.length > 2 ? parts.slice(1).join('/') : inside;
};

/** Its state, as the page names it, and why. */
const stateOf = (seen: SeenSession): Pick<Session, 'state'> & { readonly why?: string } => {
  if (seen.queued) return { state: 'queued' };
  if (seen.meta.kind === 'shell') return { state: seen.live ? 'idle' : 'ended' };
  if (seen.live) {
    return seen.state === null
      ? { state: 'starting' }
      : {
          state: seen.state.state,
          ...(seen.state.reason === undefined ? {} : { why: seen.state.reason }),
        };
  }
  const why = seen.said ?? (seen.state === null ? null : seen.state.reason);
  return { state: 'ended', ...(why ? { why } : {}) };
};

export interface ViewOf {
  readonly box: string;
  readonly home: string;
  /** What the relay has to say to it: that it went on by itself, or did not. */
  readonly note: string | null;
  /** `Mark` of the state the member has looked at. */
  readonly mark: string | null;
  /** Of a shell, once the probe has told it. */
  readonly front: Front | undefined;
}

const ATTENTION = new Set<Session['state']>(['asking', 'done', 'blocked', 'stopped', 'ended']);

/** Names one state of a session: seen once, it stays seen until the state is another one. */
export const markOf = (session: Pick<Session, 'state' | 'changedAt'>): string =>
  `${session.state} ${session.changedAt}`;

export const viewOf = (seen: SeenSession, { box, home, note, mark, front }: ViewOf): Session => {
  const { meta, state } = seen;
  const now = stateOf(seen);
  const changedAt = state === null ? meta.created : state.changed_at * 1000;
  const reason = now.why ?? note;
  const working = state !== null && seen.live;
  const dir = front?.dir ?? meta.dir;
  return {
    id: `${box}.${seen.id}`,
    box,
    kind: meta.kind,
    beside: meta.beside === null ? null : `${box}.${meta.beside}`,
    external: false,
    dir,
    name: nameOf(dir, home),
    ...(front === undefined || !seen.live ? {} : { runs: front.runs }),
    state: now.state,
    ...(reason === null ? {} : { reason }),
    goal: state?.goal ?? meta.goal,
    percent: state === null ? null : percentOf(state),
    eta:
      working && state.eta_s !== null ? { seconds: state.eta_s, range: state.eta_range_s } : null,
    startedAt: state?.started_at === undefined ? meta.created : state.started_at * 1000,
    changedAt,
    todo: { done: state?.progress[0] ?? 0, total: state?.progress[1] ?? 0 },
    prs: state?.prs ?? [],
    tokens: state?.tokens ?? 0,
    costUsd: state?.cost_usd ?? null,
    costEstimated: state?.cost_estimated === true,
    model: state?.model || meta.model,
    ask: working && state.state === 'asking' ? state.ask : null,
    unseen:
      meta.kind === 'lol' &&
      ATTENTION.has(now.state) &&
      markOf({ state: now.state, changedAt }) !== mark,
  };
};

const OTHER = 'x-';

/** A tmux session's name can hold anything; an id cannot. */
export const otherId = (name: string): string =>
  `${OTHER}${Buffer.from(name, 'utf8').toString('base64url')}`;

/** The tmux session behind an id made by `otherId`, `null` for one of ours. */
export const otherName = (id: string): string | null =>
  id.startsWith(OTHER) ? Buffer.from(id.slice(OTHER.length), 'base64url').toString('utf8') : null;

/** tmux names the program and not whose child it is, so a script of a shell counts as its prompt. */
const SHELL = /^(ba|z|fi|k|mk|da|tc|c)?sh$/;

export const viewOfOther = (other: Other, box: string, home: string): Session => ({
  id: `${box}.${otherId(other.name)}`,
  box,
  kind: 'shell',
  beside: null,
  external: true,
  dir: other.path,
  name: nameOf(other.path, home),
  runs: SHELL.test(other.cmd) ? null : other.cmd,
  state: 'idle',
  goal: other.name,
  percent: null,
  eta: null,
  startedAt: other.created * 1000,
  changedAt: other.created * 1000,
  todo: { done: 0, total: 0 },
  prs: [],
  tokens: 0,
  costUsd: null,
  costEstimated: false,
  model: null,
  ask: null,
  unseen: false,
});

/** Why a session is gone after a kill, by what the kernel said of it (`capped` of the probe). */
export const OOM_WORDS: Readonly<Record<'true' | 'false' | 'null', string>> = {
  true: 'It used all the memory that one task may have here.',
  false: 'The server ran out of memory.',
  null: 'Memory ran out, for it or for the whole server.',
};
