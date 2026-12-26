// One box of one member: its connection, its probe, its setup, its sessions, all behind `BoxHost`.
import type {
  Box,
  BoxState,
  Dir,
  Facts,
  Problem,
  Reclaim,
  Session,
  Step,
  Vitals,
} from '@web/protocol';
import { problemIn, refuse } from '../problem';
import { distrust, trust } from './authorized';
import { once, type Share, shareOf } from './bounds';
import { Keeper } from './care';
import { earlier } from './events';
import { readFacts } from './facts';
import { cloneRepo, listDirs, putFile } from './folders';
import { Follows } from './follows';
import { readToken } from './github';
import { absolute } from './new-session';
import type {
  BoxEnv,
  BoxEvents,
  BoxHost,
  BoxSpec,
  EventSink,
  Follow,
  KeyPair,
  OpenWith,
  StartSession,
  Terminal,
  TermSink,
} from './port';
import { type Probe, type Seen, SILENT, startProbe, TOO_LOUD } from './probe';
import { Recent } from './recent';
import { Sessions } from './sessions';
import { Line, type LineOptions } from './ssh/line';
import { OFFLINE } from './ssh/trunk';
import { LOL_EACH_MS, Steps } from './steps';
import { openTerminal } from './terminal/open';

/** Before a script that stays is started again on a connection that is still there. */
const AGAIN_MS = 1000;

/** Without a word of the probe, which speaks every half minute at least. */
const SILENT_MS = 90_000;

/** A release of lol that is not out yet, or a download that failed. */
const LOL_AGAIN_MS = 30 * 60_000;

const HOST_KEY = 'hostkey';
const FACTS = 'facts';

export interface HostOptions extends LineOptions {
  /** The address of lol's installer. */
  readonly installer?: string;
  readonly againMs?: number;
  readonly silentMs?: number;
  readonly lolAgainMs?: number;
}

export class Host implements BoxHost {
  readonly #env: BoxEnv;
  readonly #events: BoxEvents;
  readonly #line: Line;
  readonly #share: Share;
  /** The line for what a page asks to be read: a few at a time. */
  readonly #reader: Pick<Line, 'run'>;
  /** Asked for by several pages at once it is one read. */
  readonly #listDirs: () => Promise<readonly Dir[]>;
  readonly #measure: () => Promise<readonly Reclaim[]>;
  readonly #sessions: Sessions;
  readonly #keeper: Keeper;
  readonly #steps: Steps;
  readonly #againMs: number;
  readonly #silentMs: number;
  readonly #lolAgainMs: number;
  #spec: BoxSpec;
  #state: BoxState = 'connecting';
  #why: Problem | undefined;
  #facts: Facts | undefined;
  #vitals: Vitals | undefined;
  #told = '';
  #watched = false;
  #closed = false;
  #probe: Probe | null = null;
  /** Rises with each connection: what was begun on an older one is over. */
  #turn = 0;
  #ready = Promise.withResolvers<void>();
  /** The key was put there with the password, and is tried now. */
  #trusted = false;
  readonly #follows: Follows;
  readonly #recent: Recent;
  #lolAgain: ReturnType<typeof setTimeout> | undefined;
  #silence: ReturnType<typeof setTimeout> | undefined;

  constructor(env: BoxEnv, events: BoxEvents, options: HostOptions = {}) {
    this.#env = env;
    this.#events = events;
    this.#spec = env.spec;
    this.#againMs = options.againMs ?? AGAIN_MS;
    this.#silentMs = options.silentMs ?? SILENT_MS;
    this.#lolAgainMs = options.lolAgainMs ?? LOL_AGAIN_MS;
    this.#ready.promise.catch(() => undefined);
    const { notes } = env;
    const facts = notes.get(FACTS);
    if (facts !== null) this.#facts = JSON.parse(facts) as Facts;
    this.#recent = new Recent(notes);
    this.#line = new Line(
      {
        address: () => env.dial(this.#spec.host),
        port: env.spec.port,
        user: env.spec.user,
        key: () => env.key(),
        pinned: () => notes.get(HOST_KEY),
        pin: (hostKey) => this.#pin(hostKey),
      },
      {
        up: (by) => void this.#arrive(by),
        down: (why, refused) => this.#leave(why, refused),
      },
      options,
    );
    this.#share = shareOf(env.member);
    this.#follows = new Follows(this.#line, this.#share, this.#againMs);
    this.#reader = {
      run: (script, run) => this.#share.use(() => this.#line.run(script, run)),
    };
    this.#listDirs = once(() => listDirs(this.#reader, this.#sessions.home));
    this.#sessions = new Sessions({
      box: env.spec.id,
      notes,
      limit: () => this.#spec.limit,
      model: () => env.defaults().model,
      run: (script, run) => this.#line.run(script, run),
      keep: (bytes) => this.#share.keep(bytes),
      poke: () => this.#probe?.now(),
      changed: (session) => events.session(session),
      gone: (id) => events.sessionGone(id),
    });
    this.#keeper = new Keeper({
      line: this.#line,
      notes,
      // Until it is known no load is too much.
      cores: () => this.#facts?.cores ?? Number.POSITIVE_INFINITY,
      changed: () => this.#tell(),
      cleaned: () => this.#probe?.all(),
    });
    this.#measure = once(() => this.#keeper.measure());
    this.#steps = new Steps({
      line: this.#line,
      notes,
      providers: () => env.providers(),
      githubToken: () => env.githubToken(),
      ...(options.installer === undefined ? {} : { installer: options.installer }),
      changed: () => this.#tell(),
    });
  }

  box(): Box {
    return {
      ...this.#spec,
      state: this.#state,
      ...(this.#why === undefined ? {} : { why: this.#why }),
      ...(this.#facts === undefined ? {} : { facts: this.#facts }),
      ...(this.#vitals === undefined ? {} : { vitals: this.#vitals }),
      recent: this.#recent.list(),
      setup: this.#steps.list(),
      care: this.#keeper.care(),
    };
  }

  sessions(): readonly Session[] {
    return this.#sessions.list();
  }

  /** Tells the box when something of it but its vitals changed. */
  #tell(): void {
    if (this.#closed) return;
    const box = this.box();
    const { vitals: _, ...rest } = box;
    const now = JSON.stringify(rest);
    if (now === this.#told) return;
    this.#told = now;
    this.#events.box(box);
  }

  /** Told once, with the step that goes with it: a page must not see the new one with the old. */
  #become(state: BoxState, connect: Step['state'], why?: Problem): void {
    this.#state = state;
    this.#why = why;
    this.#steps.set('connect', connect, why?.message);
  }

  open(given: OpenWith = {}): void {
    if (this.#closed) return;
    this.#over();
    this.#trusted = false;
    this.#steps.retry();
    this.#become('connecting', 'doing');
    this.#line.open(given);
  }

  #pin(hostKey: string): void {
    const before = this.#env.notes.get(HOST_KEY);
    if (before === hostKey) return;
    this.#env.notes.set(HOST_KEY, hostKey);
    if (before === null) return;
    this.#sessions.reinstalled();
    this.#steps.forget();
  }

  /** Nothing of the connection there was goes on. */
  #over(): void {
    this.#turn += 1;
    clearTimeout(this.#lolAgain);
    clearTimeout(this.#silence);
    this.#probe?.close();
    this.#probe = null;
    this.#ready.reject(OFFLINE());
    this.#ready = Promise.withResolvers<void>();
    this.#ready.promise.catch(() => undefined);
  }

  #leave(why: Problem, refused: boolean): void {
    this.#over();
    const told =
      this.#trusted && why.code === 'refused_key'
        ? (problemIn(
            refuse(
              'refused_key',
              'Your key was added there, but the server still refuses it.',
              'Look for PubkeyAuthentication and AuthorizedKeysFile in its sshd settings.',
            ),
          ) ?? why)
        : why;
    this.#become(refused ? 'refused' : 'offline', 'failed', told);
  }

  async #arrive(by: 'key' | 'password'): Promise<void> {
    const turn = this.#turn;
    if (by === 'password') {
      try {
        await this.trust(this.#env.key());
      } catch (error) {
        if (turn !== this.#turn) return;
        const why = problemIn(error) ?? { code: 'box_failed', message: 'Your key was not added.' };
        this.#line.close();
        this.#leave(why, true);
        return;
      }
      if (turn !== this.#turn) return;
      // From here on the key alone, and at once, so that it is known to work.
      this.#trusted = true;
      this.#line.open();
      return;
    }
    this.#become(this.#steps.fresh() ? 'setup' : 'connecting', 'done');
    // First of all, also before a setup: from here on a session can start, and waits for this.
    this.syncProviders();
    this.#listen();
    void this.#sessions
      .again()
      .catch(() => undefined) // then they are told as ended, and can be opened anew
      .then(() => (turn === this.#turn ? this.#watchOver(turn) : undefined));
    this.#follows.resume();
    await this.#prepare(turn);
  }

  /** The setup steps that are due, and what the box is after them. */
  async #prepare(turn: number): Promise<void> {
    try {
      await this.#learn(turn);
      await this.#steps.run();
      await this.#learn(turn);
      await this.#ready.promise;
    } catch {
      // The connection went: the next one takes it up again. #leave has said so.
      return;
    }
    if (turn !== this.#turn) return;
    this.#become('online', 'done');
    const failed = this.#steps.get('lol').state === 'failed';
    if (!failed) this.#sessions.settled();
    clearTimeout(this.#lolAgain);
    this.#lolAgain = setTimeout(
      () => {
        if (turn !== this.#turn) return;
        this.#steps.retry('lol');
        void this.#prepare(turn);
      },
      failed ? this.#lolAgainMs : LOL_EACH_MS,
    );
  }

  async #learn(turn: number): Promise<void> {
    const facts = await readFacts(this.#line);
    if (turn !== this.#turn) return;
    this.#facts = facts;
    this.#env.notes.set(FACTS, JSON.stringify(facts));
    this.#tell();
  }

  /** A script that hangs keeps its place in the connection, so all of that goes and comes anew. */
  #listen(): void {
    clearTimeout(this.#silence);
    this.#silence = setTimeout(() => this.#line.letGo(SILENT), this.#silentMs);
  }

  async #watchOver(turn: number): Promise<void> {
    this.#sessions.begin();
    const again = (): void => {
      if (turn !== this.#turn) return;
      this.#probe = null;
      setTimeout(() => {
        if (turn === this.#turn) void this.#watchOver(turn);
      }, this.#againMs);
    };
    try {
      const probe = await startProbe(
        this.#line,
        (what, size) => turn === this.#turn && this.#hear(what, size),
        again,
        () => turn === this.#turn && this.#line.letGo(TOO_LOUD),
      );
      if (turn !== this.#turn) return probe.close();
      this.#probe = probe;
      if (this.#watched) probe.fast(true);
    } catch {
      again(); // no channel for it right now
    }
  }

  #hear(what: Seen, size: number): void {
    this.#listen();
    if (!this.#sessions.hear(what, size)) this.#line.letGo(TOO_LOUD);
    if (what.t === 'ready') {
      this.#ready.resolve();
      // Not before: the sessions of a box that is online are taken for all it has.
      if (this.#state === 'connecting') this.#become('online', 'done');
    }
    if (what.t === 'oom') this.#keeper.oom(what.name, what.capped);
    if (what.t !== 'vitals') return;
    this.#vitals = { at: Date.now(), ...what.vitals };
    this.#keeper.hear(what.vitals, what.up);
    this.#events.vitals(this.#vitals);
  }

  /** Waits for the first look at the box, as its home and its sessions are known only then. */
  async #known(): Promise<void> {
    if (!this.#line.up) throw OFFLINE();
    await this.#ready.promise;
  }

  async close(): Promise<void> {
    this.#closed = true;
    this.#over();
    this.#follows.close();
    this.#line.close();
    this.#share.leave();
  }

  edit(spec: BoxSpec): void {
    this.#spec = spec;
    this.#sessions.fill();
    this.#tell();
  }

  watch(on: boolean): void {
    if (this.#watched !== on) this.#probe?.fast(on);
    this.#watched = on;
  }

  expect(on: boolean): void {
    this.#line.expect(on);
  }

  setup(): void {
    this.#steps.again();
    if (this.#line.up) void this.#prepare(this.#turn);
    else this.open();
  }

  syncProviders(): void {
    if (this.#line.up) void this.#steps.providers().catch(() => undefined);
  }

  trust(key: KeyPair): Promise<void> {
    return trust(this.#line, key);
  }

  distrust(publicKey: string, { leaving }: { readonly leaving: boolean }): Promise<void> {
    return distrust(this.#line, publicKey, leaving ? null : this.#env.key().publicKey);
  }

  async githubToken(): Promise<string | null> {
    return this.#line.up && this.#facts?.gh ? readToken(this.#line) : null;
  }

  async dirs(): Promise<readonly Dir[]> {
    await this.#known();
    return this.#listDirs();
  }

  async clone(repo: string): Promise<Dir> {
    await this.#known();
    return cloneRepo(this.#line, this.#sessions.home, repo);
  }

  reclaim(): Promise<readonly Reclaim[]> {
    return this.#measure();
  }

  clean(ids: readonly string[]): Promise<{ readonly freed: number }> {
    return this.#keeper.clean(ids);
  }

  async github(): Promise<{ readonly url: string; readonly code: string }> {
    const turn = this.#turn;
    return this.#steps.login(() => void this.#learn(turn).catch(() => undefined));
  }

  async start(input: StartSession): Promise<Session> {
    await this.#known();
    const { state, detail } = this.#steps.get('lol');
    // Without the link a session would stand there as starting, and nobody would know why.
    if (input.kind === 'lol' && state === 'failed') {
      throw refuse('no_lol', detail ?? 'lol could not be installed there.', 'Run the setup again.');
    }
    await this.#steps.synced(); // lol reads its providers once, when it starts
    try {
      const session = await this.#sessions.start(input);
      // Where a split happened to be is nobody's choice of a folder.
      if (input.like === undefined) this.#recent.started(session.dir, session.name);
      return session;
    } catch (error) {
      if (problemIn(error)?.code === 'no_dir') {
        this.#recent.gone(absolute(input.dir, this.#sessions.home));
      }
      throw error;
    } finally {
      this.#tell();
    }
  }

  say(session: string, text: string): Promise<void> {
    return this.#sessions.talk.say(session, text);
  }

  esc(session: string): Promise<void> {
    return this.#sessions.talk.esc(session);
  }

  answer(session: string, picks: readonly number[]): Promise<void> {
    return this.#sessions.talk.answer(session, picks);
  }

  reset(session: string): Promise<void> {
    return this.#sessions.talk.reset(session);
  }

  resume(session: string): Promise<Session> {
    return this.#sessions.resume(session);
  }

  seen(session: string): void {
    this.#sessions.seen(session);
  }

  end(session: string, startedAt?: number): Promise<void> {
    return this.#sessions.end(session, startedAt);
  }

  follow(session: string, from: number | undefined, sink: EventSink): Promise<Follow> {
    return this.#follows.open(this.#sessions.place(session).id, from, sink);
  }

  earlier(session: string, before: number): ReturnType<BoxHost['earlier']> {
    const { id } = this.#sessions.place(session);
    return this.#share.use(() => earlier(this.#line, id, before, this.#share.events));
  }

  terminal(session: string, cols: number, rows: number, sink: TermSink): Promise<Terminal> {
    return openTerminal(this.#line, this.#sessions.tmux(session), cols, rows, {
      data: (bytes) => sink.data(bytes),
      end: (how) => {
        sink.end(how);
        // It is over there: off the list at once, not at the next look.
        if (how.code !== undefined) this.#probe?.now();
      },
    });
  }

  upload(
    session: string,
    name: string,
    body: ReadableStream<Uint8Array>,
    size: number,
  ): Promise<{ readonly path: string }> {
    return putFile(this.#line, this.#sessions.place(session).id, name, body, size);
  }
}
