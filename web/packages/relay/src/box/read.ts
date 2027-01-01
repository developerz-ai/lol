// What comes from a box is read, never believed: a file there can hold anything, and a value of the
// wrong kind must not stop a relay that serves other people too.
import type { Ask, LinkEvent, LinkState, Pr, Question, RunState, TodoItem } from '@web/protocol';

export type Fields = Readonly<Record<string, unknown>>;

export const fields = (value: unknown): Fields | null =>
  typeof value === 'object' && value !== null && !Array.isArray(value) ? (value as Fields) : null;

export const list = (value: unknown): readonly unknown[] => (Array.isArray(value) ? value : []);

export const number = (value: unknown, otherwise = 0): number =>
  typeof value === 'number' && Number.isFinite(value) ? value : otherwise;

export const numberOrNull = (value: unknown): number | null =>
  typeof value === 'number' && Number.isFinite(value) ? value : null;

export const text = (value: unknown): string | null => (typeof value === 'string' ? value : null);

/** A text that is kept and sent to pages: not longer than a person would read it there. */
export const short = (value: unknown, longest: number): string | null => {
  const whole = text(value);
  return whole !== null && whole.length > longest ? `${whole.slice(0, longest)}…` : whole;
};
/** No path of Linux is longer. */
export const MAX_PATH = 4096;

const NAME = 300;
const WORDS = 4000;
const MAX_PRS = 50;
const MAX_QUESTIONS = 10;

/** `null` for a line that is not a JSON object. */
export const parse = (line: string): Fields | null => {
  try {
    return fields(JSON.parse(line));
  } catch {
    return null; // half a line, or no JSON at all: there is nothing to tell from it
  }
};

const RUN_STATES: ReadonlySet<string> = new Set<RunState>([
  'idle',
  'working',
  'asking',
  'paused',
  'parked',
  'done',
  'blocked',
  'stopped',
]);

export const readPrs = (value: unknown): readonly Pr[] =>
  list(value)
    .slice(0, MAX_PRS)
    .flatMap((each) => {
      const pr = fields(each);
      const id = numberOrNull(pr?.number);
      if (pr === null || id === null) return [];
      const [repo, title] = [short(pr.repo, NAME), short(pr.title, NAME)];
      const url = text(pr.url);
      return [
        {
          number: id,
          state: short(pr.state, NAME) ?? 'open',
          ...(repo === null ? {} : { repo }),
          ...(title === null ? {} : { title }),
          ...(url === null || !url.startsWith('https://') || url.length > WORDS ? {} : { url }),
        },
      ];
    });

const readQuestions = (value: unknown): readonly Question[] =>
  list(value)
    .slice(0, MAX_QUESTIONS)
    .flatMap((each) => {
      const question = fields(each);
      const q = short(question?.q, WORDS);
      if (question === null || q === null) return [];
      const why = short(question.why, WORDS);
      return [
        {
          q,
          options: list(question.options)
            .slice(0, MAX_QUESTIONS)
            .flatMap((option) => short(option, WORDS) ?? []),
          ...(why === null ? {} : { why }),
        },
      ];
    });

const readAsk = (value: unknown): Ask | null => {
  const ask = fields(value);
  const questions = readQuestions(ask?.questions);
  return ask === null || questions.length === 0
    ? null
    : { questions, until: numberOrNull(ask.until) };
};

export type State = Omit<LinkState, 'v' | 'ask' | 'prs' | 'cwd'> & {
  readonly prs: readonly Pr[];
  readonly ask: Ask | null;
};

/** `state.json`; `null` when it is none. */
export const readState = (value: unknown): State | null => {
  const raw = fields(value);
  const state = text(raw?.state);
  if (raw === null || state === null || !RUN_STATES.has(state)) return null;
  const [reason, goal, started] = [text(raw.reason), text(raw.goal), numberOrNull(raw.started_at)];
  const [done, total] = list(raw.progress);
  return {
    state: state as RunState,
    lol: short(raw.lol, NAME) ?? '',
    pid: number(raw.pid),
    session: short(raw.session, NAME) ?? '',
    model: short(raw.model, NAME) ?? '',
    changed_at: number(raw.changed_at),
    eta_s: numberOrNull(raw.eta_s),
    eta_range_s: numberOrNull(raw.eta_range_s),
    elapsed_s: number(raw.elapsed_s),
    progress: [number(done), number(total)],
    prs: readPrs(raw.prs),
    tokens: number(raw.tokens),
    cost_usd: numberOrNull(raw.cost_usd),
    ask: readAsk(raw.ask),
    ...(reason === null ? {} : { reason }),
    ...(goal === null ? {} : { goal }),
    ...(started === null ? {} : { started_at: started }),
    ...(raw.cost_estimated === true ? { cost_estimated: true as const } : {}),
  };
};

/** One line of `events.jsonl`; the page passes over an event it does not know. */
export const readEvent = (line: string): LinkEvent | null => {
  const event = parse(line);
  return event !== null && typeof event.t === 'string' && typeof event.at === 'number'
    ? (event as unknown as LinkEvent)
    : null;
};

/** The items of a `todo` event, `[]` for anything else. */
export const readTodo = (line: string): readonly TodoItem[] => {
  const event = parse(line);
  if (event?.t !== 'todo') return [];
  return list(event.items).filter((item) => text(fields(item)?.text) !== null) as TodoItem[];
};
