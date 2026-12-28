// The lines lol writes, as a session's page reads them (`@web/protocol`, link.ts).
import type { LinkEvent, Measured, RunState } from '@web/protocol';
import {
  amount,
  type Fit,
  flag,
  isKnown,
  isRecord,
  list,
  moment,
  oneOf,
  orNull,
  row,
  text,
} from './fit';
import { pr, question, texts, todo } from './fit-model';

type EventOf<N extends LinkEvent['t']> = Omit<Extract<LinkEvent, { readonly t: N }>, 't' | 'at'>;
const pair: Fit<readonly [number, number]> = (value) => {
  const [one, two] = list(amount)(value) ?? [];
  return one === undefined || two === undefined ? undefined : [one, two];
};
const yes: Fit<true> = (value) => (value === true ? true : undefined);
const runState = oneOf<RunState>(
  'idle',
  'working',
  'asking',
  'paused',
  'parked',
  'done',
  'blocked',
  'stopped',
);
const agent = { agent: text };
const eta = { eta_s: orNull(amount), eta_range_s: orNull(amount) };

const EVENTS: { readonly [N in LinkEvent['t']]: Fit<EventOf<N>> } = {
  hello: row<EventOf<'hello'>>({ v: (v) => (v === 1 ? 1 : undefined), lol: text, cwd: text }, {}),
  session: row<EventOf<'session'>>(
    {
      id: text,
      models: row<EventOf<'session'>['models']>(
        { main: text, worker: texts, explore: text, judge: text, plan: text },
        {},
      ),
    },
    {},
  ),
  say: row<EventOf<'say'>>({ text }, {}),
  state: row<EventOf<'state'>>({ state: runState }, { reason: text }),
  todo: row<EventOf<'todo'>>({ items: todo }, {}),
  prs: row<EventOf<'prs'>>({ prs: list(pr) }, {}),
  text: row<EventOf<'text'>>({ ...agent, delta: text }, {}),
  tool: row<EventOf<'tool'>>(
    {
      ...agent,
      id: text,
      name: text,
      // As the model wrote them, which is not always an object. Whoever reads one looks what it is.
      args: (args) => (isRecord(args) ? args : {}),
    },
    {},
  ),
  tool_result: row<EventOf<'tool_result'>>({ ...agent, id: text, ok: flag, summary: text }, {}),
  agent: row<EventOf<'agent'>>(
    { id: text, role: text, state: oneOf('start', 'done'), files: texts, model: text },
    {},
  ),
  usage: row<EventOf<'usage'>>(
    {
      ...agent,
      model: text,
      in: amount,
      out: amount,
      cache_read: amount,
      cache_write: amount,
      cost_usd: orNull(amount),
    },
    { cost_estimated: yes },
  ),
  status: row<EventOf<'status'>>(
    {
      ...eta,
      tokens: amount,
      tokens_subs: amount,
      cost_usd: orNull(amount),
      prs: pair,
      progress: pair,
    },
    { cost_estimated: yes },
  ),
  pulse: row<EventOf<'pulse'>>(
    {
      ...eta,
      done: texts,
      now: texts,
      next: texts,
      prs: row<EventOf<'pulse'>['prs']>({ merged: amount, open: amount }, {}),
    },
    {},
  ),
  judge: row<EventOf<'judge'>>({ verdict: oneOf('met', 'not_met'), gaps: texts }, { wait: yes }),
  park: row<EventOf<'park'>>({ until: text }, {}),
  wait: row<EventOf<'wait'>>({ provider: text, since: text, why: text }, {}),
  wait_over: row<EventOf<'wait_over'>>({ provider: text, answered: flag }, {}),
  restart: row<EventOf<'restart'>>(agent, {}),
  compact: row<EventOf<'compact'>>({ ...agent, before: amount, after: amount }, {}),
  notice: row<EventOf<'notice'>>({ text }, {}),
  ask: row<EventOf<'ask'>>(
    { questions: list(question), until: orNull(moment) },
    { continue: text },
  ),
  answered: row<EventOf<'answered'>>(
    {
      answers: list(
        row<EventOf<'answered'>['answers'][number]>({ q: text, answer: text, by_user: flag }, {}),
      ),
    },
    {},
  ),
  done: row<EventOf<'done'>>(
    { state: oneOf('done', 'paused', 'blocked', 'stopped'), report: text },
    {
      measured: row<Measured>(
        {
          elapsed_s: amount,
          tokens: amount,
          tokens_subs: amount,
          cost_usd: orNull(amount),
          verified: texts,
          failed: texts,
          unknown: texts,
          prs: list(pr),
        },
        { cost_estimated: yes, timings: texts },
      ),
    },
  ),
  bye: row<EventOf<'bye'>>({}, {}),
};

/** One this page does not know keeps its place and its time, and says nothing. */
const event: Fit<LinkEvent> = (value) => {
  if (!isRecord(value)) return undefined;
  const at = moment(value.at);
  const { t } = value;
  if (at === undefined || typeof t !== 'string') return undefined;
  const says = isKnown(EVENTS, t) ? EVENTS[t](value) : {};
  return says === undefined ? undefined : ({ ...says, at, t } as LinkEvent);
};
export const events = list(event);
