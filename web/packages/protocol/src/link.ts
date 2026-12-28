// What a lol started with LOL_LINK=<dir> writes and reads there: docs/idea/15-contracts.md § 14.
// Lines of `events.jsonl` are the events of `lol --json` (§ 6) and those only a REPL has.
import type { Pr, Question } from './model';

export type RunState =
  | 'idle'
  | 'working'
  | 'asking'
  | 'paused'
  | 'parked'
  | 'done'
  | 'blocked'
  | 'stopped';

/** `state.json`: written anew and renamed, whenever something in it changed. */
export interface LinkState {
  readonly v: 1;
  readonly lol: string;
  readonly pid: number;
  /** lol's own session id, for `lol --resume=id:<n>`. */
  readonly session: string;
  readonly cwd: string;
  readonly model: string;
  readonly state: RunState;
  readonly reason?: string;
  /** The line the run was started with, cut over 2 KiB. */
  readonly goal?: string;
  /** Unix seconds. */
  readonly started_at?: number;
  /** When `state` last changed, not anything else in the file. */
  readonly changed_at: number;
  readonly eta_s: number | null;
  readonly eta_range_s: number | null;
  readonly elapsed_s: number;
  /** Items of the todo list: done, all. */
  readonly progress: readonly [number, number];
  readonly prs: readonly Pr[];
  readonly tokens: number;
  readonly cost_usd: number | null;
  readonly cost_estimated?: true;
  /** `until` moves on while somebody types at the terminal; the event has the first value. */
  readonly ask?: {
    readonly questions: readonly Question[];
    readonly until: number | null;
    /** Of `lol -p`, which ends with its questions: the command that goes on with the answers. */
    readonly continue?: string;
  };
}

export type TodoState = 'pending' | 'in_progress' | 'done' | 'dropped';

export interface TodoItem {
  readonly text: string;
  readonly state: TodoState;
  /** The title of the pull request it belongs to. */
  readonly pr?: string;
}

export interface Measured {
  readonly elapsed_s: number;
  readonly tokens: number;
  readonly tokens_subs: number;
  readonly cost_usd: number | null;
  readonly cost_estimated?: true;
  readonly verified: readonly string[];
  readonly failed: readonly string[];
  readonly unknown: readonly string[];
  readonly prs: readonly Pr[];
  readonly timings?: readonly string[];
}

/** One line. `at` is Unix milliseconds. An event the page does not know is passed over. */
export type LinkEvent = { readonly at: number } & (
  | { readonly t: 'hello'; readonly v: 1; readonly lol: string; readonly cwd: string }
  /** A session begins: what was known of the list, the pull requests and questions is void. */
  | {
      readonly t: 'session';
      readonly id: string;
      readonly models: {
        readonly main: string;
        readonly worker: readonly string[];
        readonly explore: string;
        readonly judge: string;
        readonly plan: string;
      };
    }
  /** What the user entered, on the terminal or through `in`; cut over 16 KiB. */
  | { readonly t: 'say'; readonly text: string }
  | { readonly t: 'state'; readonly state: RunState; readonly reason?: string }
  | { readonly t: 'todo'; readonly items: readonly TodoItem[] }
  | { readonly t: 'prs'; readonly prs: readonly Pr[] }
  | { readonly t: 'text'; readonly agent: string; readonly delta: string }
  | {
      readonly t: 'tool';
      readonly agent: string;
      readonly id: string;
      readonly name: string;
      readonly args: Readonly<Record<string, unknown>>;
    }
  | {
      readonly t: 'tool_result';
      readonly agent: string;
      readonly id: string;
      readonly ok: boolean;
      readonly summary: string;
    }
  | {
      readonly t: 'agent';
      readonly id: string;
      readonly role: string;
      readonly state: 'start' | 'done';
      readonly files: readonly string[];
      readonly model: string;
    }
  | {
      readonly t: 'usage';
      readonly agent: string;
      readonly model: string;
      readonly in: number;
      readonly out: number;
      readonly cache_read: number;
      readonly cache_write: number;
      readonly cost_usd: number | null;
      readonly cost_estimated?: true;
    }
  | {
      readonly t: 'status';
      readonly tokens: number;
      readonly tokens_subs: number;
      readonly cost_usd: number | null;
      readonly eta_s: number | null;
      readonly eta_range_s: number | null;
      readonly prs: readonly [number, number];
      readonly progress: readonly [number, number];
      readonly cost_estimated?: true;
    }
  | {
      readonly t: 'pulse';
      readonly done: readonly string[];
      readonly now: readonly string[];
      readonly next: readonly string[];
      readonly eta_s: number | null;
      readonly eta_range_s: number | null;
      readonly prs: { readonly merged: number; readonly open: number };
    }
  | {
      readonly t: 'judge';
      readonly verdict: 'met' | 'not_met';
      readonly gaps: readonly string[];
      readonly wait?: true;
    }
  | { readonly t: 'park'; readonly until: string }
  | { readonly t: 'wait'; readonly provider: string; readonly since: string; readonly why: string }
  | { readonly t: 'wait_over'; readonly provider: string; readonly answered: boolean }
  /** The agent's text since its last `usage` is void: it is asked again. */
  | { readonly t: 'restart'; readonly agent: string }
  | {
      readonly t: 'compact';
      readonly agent: string;
      readonly before: number;
      readonly after: number;
    }
  /** What lol itself says on the screen: lines with breaks and columns, to be shown as they are. */
  | { readonly t: 'notice'; readonly text: string }
  | {
      readonly t: 'ask';
      readonly questions: readonly Question[];
      readonly until: number | null;
      /** As in `state.json`. */
      readonly continue?: string;
    }
  | {
      readonly t: 'answered';
      readonly answers: readonly {
        readonly q: string;
        readonly answer: string;
        readonly by_user: boolean;
      }[];
    }
  /** A run, or a plain line, is over. The REPL goes on. */
  | {
      readonly t: 'done';
      readonly state: 'done' | 'paused' | 'blocked' | 'stopped';
      readonly report: string;
      readonly measured?: Measured;
    }
  /** The user left, or lol could not begin. A signal, a crash or a reboot writes none. */
  | { readonly t: 'bye' }
);

/** One line written to `in`. */
export type LinkInput =
  /** As if typed and entered: a message, a `/command`, a `!shell` line. */
  | { readonly t: 'line'; readonly text: string }
  | { readonly t: 'esc' }
  /** One index per question; ignored when none wait. */
  | { readonly t: 'answer'; readonly picks: readonly number[] };

/** Time done of time expected; without an ETA the todo list's share; 100 only when it is done. */
export const percentOf = (
  state: Pick<LinkState, 'state' | 'elapsed_s' | 'eta_s' | 'progress'>,
): number | null => {
  if (state.state === 'done') return 100;
  if (state.state === 'idle') return null;
  const [done, total] = state.progress;
  const share =
    state.eta_s !== null && state.elapsed_s + state.eta_s > 0
      ? state.elapsed_s / (state.elapsed_s + state.eta_s)
      : total > 0
        ? done / total
        : null;
  return share === null ? null : Math.min(99, Math.max(1, Math.round(share * 100)));
};
