// `events.jsonl` → what a reader sees. No DOM and no signals: a list of blocks, and after each
// batch the keys of those that changed. An event costs the block it touches, never the list; an
// earlier page is put before the rest by reading everything again, which gives the same list as if
// it had been there from the start, and costs a few frames for the 50,000 events of a run of days.
import type { LinkEvent, TodoItem } from '@web/protocol';
import type { Block, Lane, Mark, Now, ToolCall, ToolsBlock } from './blocks';

const MAIN = 'main';
/** A longer burst goes on in a next one, so adding a call never copies a long list. */
const BURST = 200;
/** Lines that start work held to done; after any other line lol answers and stops. */
const RUNS = /^\/(goal|feature|planx|init)\b/;

export interface Change {
  /** Blocks came or went. */
  readonly order: boolean;
  /** Blocks and lanes whose content changed; `null`: any may have, look at those that are drawn. */
  readonly touched: ReadonlySet<string> | null;
  readonly now: boolean;
}

export interface Transcript {
  /** Keys, first to last. A new array whenever it changed. */
  readonly order: () => readonly string[];
  readonly block: (key: string) => Block | undefined;
  readonly lane: (key: string) => Lane | undefined;
  readonly now: () => Now;
  /** When the last event was written. */
  readonly lastAt: () => number | null;
  readonly append: (events: readonly LinkEvent[]) => Change;
  /** One page from before everything read so far. Keys of what was there stay. */
  readonly prepend: (events: readonly LinkEvent[]) => Change;
}

const EMPTY: Now = {
  state: null,
  reason: '',
  todo: [],
  prs: [],
  ask: null,
  agents: [],
  doing: null,
};

type Draft = { -readonly [K in keyof Now]: Now[K] };

/** One speaker's open ends: main, or a lane. */
interface Voice {
  /** The text that still grows, and the burst that still takes calls. */
  text: string | null;
  burst: string | null;
  /** Text blocks since its last complete reply: void when the reply is asked again. */
  since: string[];
}

const voice = (): Voice => ({ text: null, burst: null, since: [] });

const time = (iso: string): number | null => {
  const at = Date.parse(iso);
  return Number.isNaN(at) ? null : at;
};

const same = (a: string, b: string): boolean =>
  a.replace(/\s+/g, ' ').trim() === b.replace(/\s+/g, ' ').trim();

/** `before`: the todo list as it stood before the first event. */
export const createTranscript = (before: readonly TodoItem[] = []): Transcript => {
  let events: LinkEvent[] = [];
  /** The number of the first event: earlier pages count down from 0, so a key never moves. */
  let first = 0;

  let list: string[] = [];
  let order: readonly string[] = [];
  let blocks = new Map<string, Block>();
  let lanes = new Map<string, Lane>();
  /** The lane an agent's name means now: a name comes back once its agent is done. */
  let lanesNow = new Map<string, string>();
  let voices = new Map<string, Voice>();
  /** Calls that run, by the id lol gave: where they stand. */
  let running = new Map<string, { readonly block: string; readonly call: ToolCall }>();
  /** `now` is a copy of `draft`, taken after a batch that changed it. */
  let draft: Draft = { ...EMPTY, todo: before };
  let now: Now = { ...draft };
  let goal = false;
  let session: string | null = null;
  let waiting: string | null = null;

  let moved = false;
  let turned = false;
  let touched = new Set<string>();

  const setNow = <K extends keyof Now>(what: K, value: Now[K]): void => {
    if (draft[what] === value) return;
    draft[what] = value;
    turned = true;
  };

  const put = (block: Block): string => {
    blocks.set(block.key, block);
    list.push(block.key);
    moved = true;
    return block.key;
  };

  const change = (block: Block): void => {
    blocks.set(block.key, block);
    touched.add(block.key);
  };

  const drop = (keys: readonly string[]): void => {
    if (keys.length === 0) return;
    const gone = new Set(keys);
    list = list.filter((key) => !gone.has(key));
    for (const key of keys) blocks.delete(key);
    moved = true;
  };

  const changeLane = (key: string, next: Partial<Lane>): void => {
    const lane = lanes.get(key);
    if (lane === undefined) return;
    lanes.set(key, { ...lane, ...next });
    touched.add(key);
  };

  const mark = (key: string, at: number, what: Mark): string => {
    const main = voices.get(MAIN);
    if (main !== undefined) main.burst = null;
    return put({ kind: 'mark', key, at, mark: what });
  };

  const voiceOf = (agent: string): Voice => {
    const found = voices.get(agent);
    if (found !== undefined) return found;
    const made = voice();
    voices.set(agent, made);
    return made;
  };

  const startLane = (
    key: string,
    at: number,
    id: string,
    known: Pick<Lane, 'role' | 'model' | 'files'>,
  ): void => {
    const laneKey = `lane${key}`;
    lanes.set(laneKey, {
      key: laneKey,
      id,
      ...known,
      at,
      endedAt: null,
      calls: 0,
      tokens: 0,
      items: [],
    });
    lanesNow.set(id, laneKey);
    voices.set(id, voice());
    setNow('agents', [...draft.agents, laneKey]);
    const last = blocks.get(list.at(-1) ?? '');
    if (last?.kind === 'agents') change({ ...last, lanes: [...last.lanes, laneKey] });
    else {
      voiceOf(MAIN).burst = null;
      put({ kind: 'agents', key: `agents${key}`, at, lanes: [laneKey] });
    }
  };

  /** Where a new block of this agent goes: main's list, or its lane, made when nobody saw it start. */
  const place = (agent: string, block: Block, key: string): void => {
    if (agent === MAIN) {
      put(block);
      return;
    }
    if (!lanesNow.has(agent)) {
      const open = voices.get(agent);
      startLane(key, block.at, agent, { role: '', model: '', files: [] });
      if (open !== undefined) voices.set(agent, open);
    }
    const lane = lanes.get(lanesNow.get(agent) ?? '');
    if (lane === undefined) return;
    blocks.set(block.key, block);
    changeLane(lane.key, { items: [...lane.items, block.key] });
  };

  const onText = (key: string, at: number, agent: string, delta: string): void => {
    const who = voiceOf(agent);
    const open = who.text === null ? undefined : blocks.get(who.text);
    if (open?.kind === 'text') {
      change({ ...open, text: open.text + delta });
    } else {
      // Models end a reply of calls alone with a blank line: no words, and no end of the burst.
      const text = delta.replace(/^\s*\n/, '');
      if (text.trim() === '') return;
      who.text = key;
      who.burst = null;
      who.since.push(key);
      place(agent, { kind: 'text', key, at, text }, key);
    }
    if (agent === MAIN) setNow('doing', 'writing');
  };

  const onTool = (key: string, event: Extract<LinkEvent, { t: 'tool' }>): void => {
    const who = voiceOf(event.agent);
    who.text = null;
    const call: ToolCall = {
      key,
      name: event.name,
      args: event.args,
      at: event.at,
      state: 'runs',
      summary: '',
      endedAt: null,
    };
    const burst = who.burst === null ? undefined : blocks.get(who.burst);
    if (burst?.kind === 'tools' && burst.calls.length < BURST) {
      change({ ...burst, calls: [...burst.calls, call] });
    } else {
      who.burst = key;
      place(event.agent, { kind: 'tools', key, at: event.at, calls: [call] }, key);
    }
    running.set(`${event.agent} ${event.id}`, { block: who.burst ?? key, call });
    if (event.agent === MAIN) setNow('doing', call);
    else {
      const lane = lanes.get(lanesNow.get(event.agent) ?? '');
      if (lane !== undefined) changeLane(lane.key, { calls: lane.calls + 1 });
    }
  };

  const settle = (id: string, end: Partial<ToolCall>): void => {
    const at = running.get(id);
    if (at === undefined) return;
    running.delete(id);
    const block = blocks.get(at.block) as ToolsBlock | undefined;
    if (block === undefined) return;
    const calls = block.calls.map((call) =>
      call.key === at.call.key ? { ...call, ...end } : call,
    );
    change({ ...block, calls });
  };

  /** The newest of main's calls that still run. */
  const doing = (): ToolCall | null => {
    let last: ToolCall | null = null;
    for (const [id, { call }] of running) if (id.startsWith(`${MAIN} `)) last = call;
    return last;
  };

  /** lol stopped: nothing runs any more, whatever was not said. */
  const halt = (at: number): void => {
    for (const id of [...running.keys()]) settle(id, { state: 'cut', endedAt: at });
    for (const key of draft.agents) changeLane(key, { endedAt: at });
    lanesNow = new Map();
    voices = new Map();
    waiting = null;
    setNow('agents', []);
    setNow('doing', null);
    setNow('ask', null);
  };

  const onEnd = (key: string, event: Extract<LinkEvent, { t: 'done' }>): void => {
    halt(event.at);
    const measured = event.measured ?? null;
    const run =
      goal ||
      (measured !== null &&
        [measured.verified, measured.failed, measured.unknown, measured.prs].some(
          (rows) => rows.length > 0,
        ));
    // The report is main's last reply, said already: a run shows it as the report alone, an
    // answer to a message as the words alone.
    const said = list.findLast((at) => ['text', 'say', 'end'].includes(blocks.get(at)?.kind ?? ''));
    const last = blocks.get(said ?? '');
    const twice = last?.kind === 'text' && same(last.text, event.report);
    if (twice && run) drop([last.key]);
    const report = twice && !run ? '' : event.report;
    put({ kind: 'end', key, at: event.at, state: event.state, run, report, measured });
    if (event.state === 'done') goal = false;
    setNow('state', event.state);
  };

  const onAgent = (key: string, event: Extract<LinkEvent, { t: 'agent' }>): void => {
    if (event.state === 'start') {
      const { role, model, files } = event;
      startLane(key, event.at, event.id, { role, model, files });
      return;
    }
    const lane = lanesNow.get(event.id);
    if (lane === undefined) return;
    for (const id of [...running.keys()]) {
      if (id.startsWith(`${event.id} `)) settle(id, { state: 'cut', endedAt: event.at });
    }
    changeLane(lane, { endedAt: event.at });
    lanesNow.delete(event.id);
    voices.delete(event.id);
    setNow(
      'agents',
      draft.agents.filter((key) => key !== lane),
    );
  };

  const onSession = (key: string, event: Extract<LinkEvent, { t: 'session' }>): void => {
    if (session !== null && session !== event.id) {
      halt(event.at);
      goal = false;
      mark(key, event.at, { is: 'fresh' });
    }
    session = event.id;
    setNow('todo', EMPTY.todo);
    setNow('prs', EMPTY.prs);
    setNow('ask', null);
  };

  const read = (event: LinkEvent, key: string): void => {
    const { at } = event;
    switch (event.t) {
      case 'hello':
        if (list.length > 0) {
          halt(at);
          mark(key, at, { is: 'again', lol: event.lol });
        }
        return;
      case 'session':
        onSession(key, event);
        return;
      case 'say':
        if (RUNS.test(event.text)) goal = true;
        // The `session` event that follows is another conversation, whoever knew the last one.
        if (/^\/clear\b/.test(event.text)) session ??= '';
        voiceOf(MAIN).burst = null;
        put({ kind: 'say', key, at, text: event.text });
        return;
      case 'state':
        setNow('state', event.state);
        setNow('reason', event.reason ?? '');
        if (event.state !== 'asking') setNow('ask', null);
        return;
      case 'todo':
        setNow('todo', event.items);
        return;
      case 'prs':
        setNow('prs', event.prs);
        return;
      case 'text':
        onText(key, at, event.agent, event.delta);
        return;
      case 'tool':
        onTool(key, event);
        return;
      case 'tool_result':
        settle(`${event.agent} ${event.id}`, {
          state: event.ok ? 'ok' : 'failed',
          summary: event.summary,
          endedAt: at,
        });
        if (event.agent === MAIN) setNow('doing', doing());
        return;
      case 'agent':
        onAgent(key, event);
        return;
      case 'usage': {
        // The end of a complete reply.
        const who = voices.get(event.agent);
        if (who !== undefined) {
          who.text = null;
          who.since = [];
        }
        if (event.agent === MAIN && draft.doing === 'writing') setNow('doing', null);
        const lane = lanes.get(lanesNow.get(event.agent) ?? '');
        if (lane !== undefined) {
          const used = event.in + event.out + event.cache_read + event.cache_write;
          changeLane(lane.key, { tokens: lane.tokens + used });
        }
        return;
      }
      case 'restart': {
        const who = voices.get(event.agent);
        if (who === undefined) return;
        const lane = lanes.get(lanesNow.get(event.agent) ?? '');
        if (lane === undefined) drop(who.since);
        else if (who.since.length > 0) {
          const gone = new Set(who.since);
          changeLane(lane.key, { items: lane.items.filter((item) => !gone.has(item)) });
          for (const item of gone) blocks.delete(item);
        }
        who.text = null;
        who.since = [];
        return;
      }
      case 'pulse': {
        const { done, now: doingNow, next } = event;
        mark(key, at, { is: 'pulse', done, now: doingNow, next });
        return;
      }
      case 'judge':
        mark(key, at, {
          is: 'judge',
          met: event.verdict === 'met',
          waits: event.wait === true,
          gaps: event.gaps,
        });
        return;
      case 'park':
        mark(key, at, { is: 'park', until: time(event.until) });
        return;
      case 'wait': {
        const { provider, why } = event;
        waiting = mark(key, at, { is: 'wait', provider, why, answered: null, until: null });
        return;
      }
      case 'wait_over': {
        const block = blocks.get(waiting ?? '');
        waiting = null;
        if (block?.kind !== 'mark' || block.mark.is !== 'wait') return;
        change({ ...block, mark: { ...block.mark, answered: event.answered, until: at } });
        return;
      }
      case 'compact':
        if (event.agent === MAIN) {
          mark(key, at, { is: 'compact', before: event.before, after: event.after });
        }
        return;
      case 'notice':
        mark(key, at, { is: 'notice', text: event.text });
        return;
      case 'ask':
        setNow('ask', { questions: event.questions, until: event.until });
        return;
      case 'answered':
        setNow('ask', null);
        voiceOf(MAIN).burst = null;
        put({
          kind: 'answers',
          key,
          at,
          answers: event.answers.map(({ q, answer, by_user }) => ({ q, answer, byUser: by_user })),
        });
        return;
      case 'done':
        onEnd(key, event);
        return;
      case 'bye':
        halt(at);
        mark(key, at, { is: 'bye' });
        return;
      default:
        // `status` is the relay's to tell, and a newer lol may write what this page does not know.
        return;
    }
  };

  const readAll = (batch: readonly LinkEvent[], from: number): Change => {
    moved = false;
    turned = false;
    touched = new Set();
    batch.forEach((event, index) => {
      read(event, String(from + index));
    });
    if (moved) order = [...list];
    if (turned) now = { ...draft };
    return { order: moved, touched, now: turned };
  };

  return {
    order: () => order,
    block: (key) => blocks.get(key),
    lane: (key) => lanes.get(key),
    now: () => now,
    lastAt: () => events.at(-1)?.at ?? null,
    append: (batch) => {
      const from = first + events.length;
      for (const event of batch) events.push(event);
      return readAll(batch, from);
    },
    prepend: (batch) => {
      events = [...batch, ...events];
      first -= batch.length;
      list = [];
      blocks = new Map();
      lanes = new Map();
      lanesNow = new Map();
      voices = new Map();
      running = new Map();
      draft = { ...EMPTY, todo: before };
      goal = false;
      session = null;
      waiting = null;
      readAll(events, first);
      now = { ...draft };
      return { order: true, touched: null, now: true };
    },
  };
};
