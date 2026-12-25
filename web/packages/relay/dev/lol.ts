// A scripted lol: plays a plot in real time, or ahead of it to have a past, and hears what is typed.
import {
  type Ask,
  type Pr,
  percentOf,
  type Question,
  type RunState,
  type Session,
} from '@web/protocol';
import { Journal, type Told } from './journal';
import { type Beat, MAIN, type PlotOptions, plotOf, replyTo } from './plot';

type Known = Pick<
  Session,
  | 'state'
  | 'reason'
  | 'goal'
  | 'percent'
  | 'eta'
  | 'startedAt'
  | 'changedAt'
  | 'todo'
  | 'prs'
  | 'tokens'
  | 'costUsd'
  | 'model'
  | 'ask'
>;

/** How far a run is when the scenario begins: a share of it, or to its question or end. */
export type Until = number | 'asking' | 'done';

export interface Past extends Omit<PlotOptions, 'asks'> {
  readonly until: Until;
  /** Starts anew when it is done, so that there is always something at work to look at. */
  readonly forever?: boolean;
}

/** A beat of the script stands for more work than it takes to play. */
const STRETCH = 12;
const REST = 4_000;

const ASK_LASTS = 10 * 60_000;

export class Lol {
  readonly journal = new Journal();
  private plot: Generator<Beat, void, readonly number[]> | null = null;
  private timer: ReturnType<typeof setTimeout> | null = null;
  private clock = Date.now();
  private live = true;
  private again: PlotOptions | null = null;
  private state: RunState = 'idle';
  private reason: string | undefined;
  private goal: string | null = null;
  private startedAt = Date.now();
  private changedAt = Date.now();
  private ask: Ask | null = null;
  private progress: readonly [number, number] = [0, 0];
  private prs: readonly Pr[] = [];
  private tokens = 0;
  private cost: number | null = null;
  private eta: { readonly seconds: number; readonly range: number | null } | null = null;

  constructor(
    dir: string,
    private readonly changed: () => void,
    private readonly pace: number,
    private readonly model = MAIN,
  ) {
    this.tell({ t: 'hello', v: 1, lol: '1.9.0', cwd: dir });
  }

  known(): Known {
    const elapsed = (Date.now() - this.startedAt) / 1000;
    return {
      state: this.state,
      ...(this.reason === undefined ? {} : { reason: this.reason }),
      goal: this.goal,
      percent: percentOf({
        state: this.state,
        elapsed_s: elapsed,
        eta_s: this.eta?.seconds ?? null,
        progress: this.progress,
      }),
      eta: this.state === 'working' || this.state === 'asking' ? this.eta : null,
      startedAt: this.startedAt,
      changedAt: this.changedAt,
      todo: { done: this.progress[0], total: this.progress[1] },
      prs: this.prs,
      tokens: this.tokens,
      costUsd: this.cost,
      model: this.model,
      ask: this.ask,
    };
  }

  /** A run that began before the relay did. */
  past({ until, forever, ...run }: Past): void {
    const options = { ...run, asks: !forever && until !== 'done' };
    this.plot = plotOf(options);
    this.live = false;
    // Once to see how long it takes, then again with the times it would have had.
    const beats: number[] = [];
    const rehearsal = plotOf(options);
    for (let beat = rehearsal.next([]); !beat.done; beat = rehearsal.next([])) {
      beats.push(beat.value.wait);
    }
    const most = typeof until === 'number' ? Math.floor(beats.length * until) : beats.length;
    this.clock = Date.now() - beats.slice(0, most).reduce((sum, wait) => sum + wait, 0) * STRETCH;
    this.startedAt = this.clock;
    for (let done = 0; done < most; done += 1) {
      const next = this.plot.next([]);
      if (next.done) break;
      const { wait, ask, tell } = next.value;
      this.clock += wait * STRETCH;
      if (tell !== undefined) this.tell(tell);
      if (ask === undefined) continue;
      this.wait(ask);
      if (until === 'asking') break;
      this.answered([], false);
    }
    this.live = true;
    if (forever) this.again = options;
    if (typeof until === 'number') this.play([]);
  }

  /** The state a run is left in, for the ones that do not move. */
  rest(state: RunState, reason?: string, report?: string): void {
    this.stop();
    if (state === 'parked') {
      this.tell({ t: 'park', until: new Date(Date.now() + 47 * 60_000).toISOString() });
    }
    if (state === 'blocked' || state === 'stopped' || state === 'paused') {
      this.tell({ t: 'done', state, report: report ?? '' });
    }
    this.tell(reason === undefined ? { t: 'state', state } : { t: 'state', state, reason });
  }

  say(text: string): void {
    if (this.state === 'working' || this.state === 'asking') {
      this.tell({ t: 'say', text });
      this.tell({ t: 'notice', text: '▸ taken into the run' });
      if (this.state === 'asking') this.resume([], true);
      return;
    }
    this.stop();
    this.reason = undefined;
    this.state = 'working'; // never idle between the line and the first word about it
    if (text.startsWith('/goal ')) {
      this.startedAt = Date.now();
      this.plot = plotOf({ goal: text.slice(6), rounds: 1, asks: true });
    } else {
      this.plot = replyTo(text);
    }
    this.play([]);
  }

  esc(): void {
    if (this.state !== 'working' && this.state !== 'asking') return;
    this.stop();
    this.ask = null;
    this.tell({ t: 'done', state: 'paused', report: '' });
    this.tell({ t: 'state', state: 'paused' });
  }

  answer(picks: readonly number[]): boolean {
    if (this.ask === null) return false;
    this.resume(picks, true);
    return true;
  }

  reset(): void {
    this.stop();
    this.ask = null;
    this.goal = null;
    this.progress = [0, 0];
    this.prs = [];
    this.tokens = 0;
    this.cost = null;
    this.eta = null;
    this.reason = undefined;
    this.tell({ t: 'notice', text: 'a new session' });
    this.tell({ t: 'todo', items: [] });
    this.tell({ t: 'prs', prs: [] });
    this.tell({ t: 'state', state: 'idle' });
  }

  stop(): void {
    if (this.timer !== null) clearTimeout(this.timer);
    this.timer = null;
  }

  private play(picks: readonly number[]): void {
    const next = this.plot?.next(picks);
    if (next === undefined) return;
    if (next.done) {
      const { again } = this;
      if (again === null) return;
      this.timer = setTimeout(() => {
        this.startedAt = Date.now();
        this.eta = null;
        this.plot = plotOf(again);
        this.play([]);
      }, REST * this.pace);
      return;
    }
    const beat = next.value;
    this.timer = setTimeout(() => {
      if (beat.tell !== undefined) this.tell(beat.tell);
      if (beat.ask === undefined) this.play([]);
      else this.wait(beat.ask);
    }, beat.wait * this.pace);
  }

  private wait(questions: readonly Question[]): void {
    const until = Date.now() + ASK_LASTS;
    this.ask = { questions, until };
    this.tell({ t: 'ask', questions, until });
    this.tell({ t: 'state', state: 'asking' });
    if (this.live) this.timer = setTimeout(() => this.resume([], false), ASK_LASTS);
  }

  private answered(picks: readonly number[], byUser: boolean): void {
    const answers = (this.ask?.questions ?? []).map((question, index) => ({
      q: question.q,
      answer: question.options[picks[index] ?? 0] ?? '',
      by_user: byUser,
    }));
    this.ask = null;
    this.tell({ t: 'answered', answers });
    this.tell({ t: 'state', state: 'working' });
  }

  private resume(picks: readonly number[], byUser: boolean): void {
    this.stop();
    this.answered(picks, byUser);
    this.play(picks);
  }

  /** What the event says also changes what the list of sessions shows. */
  private tell(told: Told): void {
    const at = this.live ? Date.now() : this.clock;
    this.journal.add(told, at);
    switch (told.t) {
      case 'say':
        this.goal ??= told.text;
        break;
      case 'state':
        this.state = told.state;
        this.reason = told.reason;
        this.changedAt = at;
        break;
      case 'todo':
        this.progress = [
          told.items.filter((item) => item.state === 'done').length,
          told.items.length,
        ];
        break;
      case 'prs':
        this.prs = told.prs;
        break;
      case 'status':
        this.tokens = told.tokens;
        this.cost = told.cost_usd;
        this.eta = told.eta_s === null ? null : { seconds: told.eta_s, range: told.eta_range_s };
        break;
      default:
        return;
    }
    if (this.live) this.changed();
  }
}
