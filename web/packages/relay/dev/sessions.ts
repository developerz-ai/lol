// The sessions of a scripted server: started, queued, talked to, looked at. `box.ts` is the rest.
import type { Box, Dir, Session } from '@web/protocol';
import type { BoxEvents, BoxSpec, EventSink, StartSession, TermSink } from '../src/box/port';
import { nameOf } from '../src/box/view';
import { refuse } from '../src/problem';
import { Lol, type Past } from './lol';
import { lolTerminal, shellTerminal } from './shell';

export const HOME = '/home/me';

export interface SessionPlot extends Omit<Past, 'rounds'> {
  readonly name: string;
  readonly rounds?: number;
  /** Left in this state instead of playing on. */
  readonly rest?: 'paused' | 'parked' | 'blocked' | 'stopped';
  readonly reason?: string;
  readonly report?: string;
  readonly unseen?: boolean;
  readonly queued?: boolean;
  readonly ended?: boolean;
  readonly shell?: boolean;
  readonly external?: boolean;
}

interface Live {
  session: Session;
  readonly lol: Lol | null;
  /** The line of one that waits in the queue. */
  readonly line: string | null;
}

export abstract class ScriptedSessions {
  protected abstract readonly folders: Dir[];
  private recent: string[] = [];
  private readonly live = new Map<string, Live>();
  private readonly timers = new Set<ReturnType<typeof setTimeout>>();
  private numbers = 0;

  constructor(
    protected spec: BoxSpec,
    protected readonly events: BoxEvents,
    /** What every wait is multiplied with: 1 is real time, 0 is at once. */
    private readonly pace: number,
  ) {}

  /** Throws `offline` while nothing can be asked of the server. */
  protected abstract ready(): void;
  protected abstract get hostname(): string;
  abstract box(): Box;

  /** The folders something was started in, the latest first. */
  protected folderList(): NonNullable<Box['recent']> {
    const latest = [...new Set(this.recent)].slice(0, 8);
    return latest.map((path) => ({ path, name: nameOf(path, HOME) }));
  }

  protected later(millis: number, act: () => void | Promise<void>): void {
    const timer = setTimeout(() => {
      this.timers.delete(timer);
      void act();
    }, millis * this.pace);
    this.timers.add(timer);
  }

  protected takes(millis: number): Promise<void> {
    return Bun.sleep(millis * this.pace);
  }

  protected stopSessions(): void {
    for (const timer of this.timers) clearTimeout(timer);
    for (const { lol } of this.live.values()) lol?.stop();
  }

  sessions(): readonly Session[] {
    return [...this.live.values()].map((live) => live.session);
  }

  private add(input: StartSession, plot?: SessionPlot): Live {
    this.numbers += 1;
    const id = `${this.spec.id}.${this.numbers}`;
    const dir = this.dirOf(input);
    const now = Date.now();
    const queued = plot?.queued ?? (input.kind === 'lol' && plot === undefined && !this.hasRoom());
    const session: Session = {
      id,
      box: this.spec.id,
      kind: input.kind,
      beside: this.besideOf(input.beside),
      external: plot?.external ?? false,
      dir,
      name: nameOf(dir, HOME),
      ...(input.kind === 'shell' ? { runs: null } : {}),
      state: queued ? 'queued' : input.kind === 'lol' ? 'starting' : 'idle',
      goal: input.kind === 'lol' ? (input.line?.replace(/^\/goal /, '') ?? null) : null,
      percent: null,
      eta: null,
      startedAt: now,
      changedAt: now,
      todo: { done: 0, total: 0 },
      prs: [],
      tokens: 0,
      costUsd: null,
      costEstimated: false,
      model: input.kind === 'lol' ? (input.model ?? null) : null,
      ask: null,
      unseen: plot?.unseen ?? false,
    };
    const lol =
      input.kind === 'lol' ? new Lol(dir, () => this.update(id), this.pace, input.model) : null;
    const live: Live = { session, lol, line: input.line ?? null };
    this.live.set(id, live);
    return live;
  }

  private dirOf({ dir, like }: StartSession): string {
    const there = like === undefined ? undefined : this.live.get(like)?.session.dir;
    return there ?? dir.replace(/^~/, HOME);
  }

  /** A shell beside a shell is beside the lol of that one. */
  private besideOf(id: string | undefined): string | null {
    const other = id === undefined ? undefined : this.live.get(id)?.session;
    return other?.kind === 'shell' ? other.beside : (other?.id ?? null);
  }

  private update(id: string): void {
    const live = this.live.get(id);
    if (live?.lol == null || live.session.state === 'queued') return;
    const known = live.lol.known();
    const { reason: _, ...rest } = live.session;
    const ends = ['asking', 'done', 'blocked', 'stopped'].includes(known.state);
    const unseen = known.state === live.session.state ? live.session.unseen : ends;
    live.session = { ...rest, ...known, goal: known.goal ?? rest.goal, unseen };
    this.events.session(live.session);
    this.queue();
  }

  protected seed(plot: SessionPlot): void {
    const dir = `${HOME}/workspace/${plot.name}`;
    const kind = plot.shell ? 'shell' : 'lol';
    const live = this.add({ dir, kind, line: `/goal ${plot.goal}` }, plot);
    this.recent.push(dir);
    if (live.lol === null || plot.queued) return;
    live.lol.past({ rounds: 1, ...plot });
    if (plot.rest !== undefined) live.lol.rest(plot.rest, plot.reason, plot.report);
    live.session = {
      ...live.session,
      ...live.lol.known(),
      ...(plot.ended ? { state: 'ended' as const } : {}),
      unseen: plot.unseen ?? false,
    };
    if (plot.ended) live.lol.stop();
  }

  private hasRoom(): boolean {
    let busy = 0;
    for (const { session } of this.live.values()) {
      if (session.kind === 'lol' && ['starting', 'working', 'asking'].includes(session.state)) {
        busy += 1;
      }
    }
    return busy < this.spec.limit;
  }

  protected queue(): void {
    for (const live of this.live.values()) {
      if (live.session.state === 'queued' && this.hasRoom()) this.begin(live);
    }
  }

  private begin(live: Live): void {
    live.session = { ...live.session, state: 'starting', startedAt: Date.now() };
    this.events.session(live.session);
    this.later(1_200, () => {
      if (live.line === null) live.lol?.rest('idle');
      else live.lol?.say(live.line);
    });
  }

  private find(id: string): Live {
    const live = this.live.get(id);
    if (live === undefined) throw refuse('not_found', 'This session is gone.');
    return live;
  }

  private lolOf(id: string): Lol {
    this.ready();
    const { lol, session } = this.find(id);
    if (lol === null) throw refuse('invalid', 'This is a shell, not a lol.');
    if (session.state === 'queued') throw refuse('invalid', 'It waits for its turn.');
    if (session.state === 'ended') throw refuse('invalid', 'It ended. Resume it first.');
    return lol;
  }

  async start(input: StartSession): Promise<Session> {
    this.ready();
    await this.takes(300);
    const live = this.add(input);
    if (input.like === undefined) this.recent = [live.session.dir, ...this.recent];
    this.events.session(live.session);
    this.events.box(this.box());
    if (live.session.state === 'starting') this.begin(live);
    return live.session;
  }

  async say(id: string, text: string): Promise<void> {
    this.lolOf(id).say(text);
  }

  async esc(id: string): Promise<void> {
    this.lolOf(id).esc();
  }

  async answer(id: string, picks: readonly number[]): Promise<void> {
    if (!this.lolOf(id).answer(picks)) throw refuse('invalid', 'It asks nothing any more.');
  }

  async reset(id: string): Promise<void> {
    this.lolOf(id).reset();
    const live = this.find(id);
    live.session = { ...live.session, goal: null };
    this.events.session(live.session);
  }

  /** One that waits starts now, over the limit; one that ended goes on. */
  async resume(id: string): Promise<Session> {
    this.ready();
    const live = this.find(id);
    if (live.session.state === 'queued') {
      this.begin(live);
      return live.session;
    }
    if (live.session.state !== 'ended') throw refuse('invalid', 'It still runs.');
    this.begin(live);
    return live.session;
  }

  seen(id: string): void {
    const live = this.find(id);
    if (!live.session.unseen) return;
    live.session = { ...live.session, unseen: false };
    this.events.session(live.session);
  }

  async end(id: string): Promise<void> {
    const { lol, session } = this.find(id);
    if (session.external) {
      throw refuse('invalid', 'Somebody else started this one; it is not closed from here.');
    }
    lol?.stop();
    this.live.delete(id);
    this.events.sessionGone(id);
    this.queue();
  }

  async follow(id: string, from: number | undefined, sink: EventSink) {
    const { lol } = this.find(id);
    if (lol === null) throw refuse('invalid', 'A shell has no agent to follow.');
    return lol.journal.follow(from, sink);
  }

  async earlier(id: string, before: number) {
    const { lol } = this.find(id);
    if (lol === null) throw refuse('invalid', 'A shell has no agent to follow.');
    await this.takes(200);
    return lol.journal.earlier(before);
  }

  async terminal(id: string, cols: number, rows: number, sink: TermSink) {
    this.ready();
    const { lol, session } = this.find(id);
    if (session.state === 'queued') throw refuse('invalid', 'It waits for its turn.');
    if (lol !== null) return lolTerminal(lol, sink);
    return shellTerminal(sink, {
      ...{ host: this.hostname, home: HOME, dir: session.dir, cols, rows },
      later: (millis, act) => this.later(millis, act),
      now: (dir, runs) => {
        const live = this.find(id);
        live.session = { ...live.session, dir, name: nameOf(dir, HOME), runs };
        this.events.session(live.session);
      },
      exited: () => {
        if (!session.external) void this.end(id);
      },
    });
  }

  async upload(id: string, name: string, body: ReadableStream<Uint8Array>) {
    this.ready();
    this.find(id);
    for await (const _ of body) await this.takes(20);
    return { path: `tmp/uploads/${name.replaceAll(/[^\w.-]/g, '-')}` };
  }
}
