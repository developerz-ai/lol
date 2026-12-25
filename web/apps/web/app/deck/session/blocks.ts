// What the agent view draws: one block per thing a reader sees. Written by `transcript.ts`, which
// replaces a block that changed and never edits one, so a row redraws only for its own block.
import type { LinkEvent, Measured, Pr, Question, RunState, TodoItem } from '@web/protocol';

/** `cut`: it never answered, because lol stopped or left. */
export type CallState = 'runs' | 'ok' | 'failed' | 'cut';

export interface ToolCall {
  /** Unique in the transcript; a provider's own call ids are not. */
  readonly key: string;
  readonly name: string;
  readonly args: Readonly<Record<string, unknown>>;
  readonly at: number;
  readonly state: CallState;
  /** The first line of the result. */
  readonly summary: string;
  readonly endedAt: number | null;
}

export type Mark =
  | {
      readonly is: 'judge';
      readonly met: boolean;
      readonly waits: boolean;
      readonly gaps: readonly string[];
    }
  | {
      readonly is: 'pulse';
      readonly done: readonly string[];
      readonly now: readonly string[];
      readonly next: readonly string[];
    }
  | { readonly is: 'compact'; readonly before: number; readonly after: number }
  /** A provider is down. `answered` once it is back, `null` while it is not. */
  | {
      readonly is: 'wait';
      readonly provider: string;
      readonly why: string;
      readonly answered: boolean | null;
      readonly until: number | null;
    }
  /** Out of fuel until then. */
  | { readonly is: 'park'; readonly until: number | null }
  | { readonly is: 'notice'; readonly text: string }
  /** lol was started again in the same place. */
  | { readonly is: 'again'; readonly lol: string }
  /** `/clear`: what follows is another conversation. */
  | { readonly is: 'fresh' }
  | { readonly is: 'bye' };

export interface Answer {
  readonly q: string;
  readonly answer: string;
  readonly byUser: boolean;
}

export type EndState = Extract<LinkEvent, { t: 'done' }>['state'];

interface Placed {
  readonly key: string;
  readonly at: number;
}

export type SayBlock = Placed & { readonly kind: 'say'; readonly text: string };
export type TextBlock = Placed & { readonly kind: 'text'; readonly text: string };
/** Calls with no word between them. */
export type ToolsBlock = Placed & { readonly kind: 'tools'; readonly calls: readonly ToolCall[] };
/** Subagents started one after the other: the keys of their lanes. */
export type AgentsBlock = Placed & { readonly kind: 'agents'; readonly lanes: readonly string[] };
export type MarkBlock = Placed & { readonly kind: 'mark'; readonly mark: Mark };
export type AnswersBlock = Placed & {
  readonly kind: 'answers';
  readonly answers: readonly Answer[];
};
export type EndBlock = Placed & {
  readonly kind: 'end';
  readonly state: EndState;
  /** Work that was held to done, as `/goal`; else the end of an answer to a message. */
  readonly run: boolean;
  /** Empty when the words above say it already. */
  readonly report: string;
  readonly measured: Measured | null;
};

export type Block =
  | SayBlock
  | TextBlock
  | ToolsBlock
  | AgentsBlock
  | MarkBlock
  | AnswersBlock
  | EndBlock;

/** One subagent: its own words and calls, apart from main's. */
export interface Lane {
  readonly key: string;
  /** Its name: `worker:src/cart`. */
  readonly id: string;
  /** Empty when its start lies before what was read. */
  readonly role: string;
  readonly model: string;
  readonly files: readonly string[];
  readonly at: number;
  readonly endedAt: number | null;
  readonly calls: number;
  readonly tokens: number;
  /** Keys of its text and tools blocks. */
  readonly items: readonly string[];
}

export interface Asking {
  readonly questions: readonly Question[];
  readonly until: number | null;
}

/** What holds at the end of what was read. */
export interface Now {
  readonly state: RunState | null;
  readonly reason: string;
  readonly todo: readonly TodoItem[];
  readonly prs: readonly Pr[];
  readonly ask: Asking | null;
  /** Lanes of subagents that work. */
  readonly agents: readonly string[];
  /** What main does: a call that runs, or writing. */
  readonly doing: ToolCall | 'writing' | null;
}
