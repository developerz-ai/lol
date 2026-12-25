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
import { once, type Share, shareOf } from './bounds';
import { Keeper } from './care';
import { earlier, Following } from './events';
import { readFacts } from './facts';
import { cloneRepo, listDirs, putFile } from './folders';
import { readToken } from './github';
import { sameKey } from './keys';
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
import { type Probe, type Seen, startProbe, TOO_LOUD } from './probe';
import keysScript from './scripts/keys.sh' with { type: 'text' };
import { Sessions } from './sessions';
import { Line, type LineOptions, type Ran } from './ssh/line';
import { Steps } from './steps';
import { openTerminal } from './terminal/open';

/** Before a script that stays is started again on a connection that is still there. */
const AGAIN_MS = 1000;

/** A release of lol that is not out yet, or a download that failed. */
const LOL_AGAIN_MS = 30 * 60_000;

const HOST_KEY = 'hostkey';
const FACTS = 'facts';
const RECENT = 'recent';
const MOST_RECENT = 8;

export interface HostOptions extends LineOptions {
  /** The address of lol's installer. */
  readonly installer?: string;
  readonly againMs?: number;
  readonly lolAgainMs?: number;
}

const OFFLINE = () => refuse('offline', 'The server is not connected right now.');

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
  readonly #follows = new Set<Following>();
  #recent: NonNullable<Box['recent']>;
  #lolAgain: ReturnType<typeof setTimeout> | undefined;

  constructor(env: BoxEnv, events: BoxEvents, options: HostOptions = {}) {
    this.#env = env;
    this.#events = events;
    this.#spec = env.spec;
    this.#againMs = options.againMs ?? AGAIN_MS;
    this.#lolAgainMs = options.lolAgainMs ?? LOL_AGAIN_MS;
    this.#ready.promise.catch(() => undefined);
    const { notes } = env;
    const facts = notes.get(FACTS);
    if (facts !== null) this.#facts = JSON.parse(facts) as Facts;
    this.#recent = JSON.parse(notes.get(RECENT) ?? '[]') as NonNullable<Box['recent']>;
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
      recent: this.#recent,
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
    this.#become(this.#steps.fresh() ? 'setup' : 'online', 'done');
    // First of all, also before a setup: from here on a session can start, and waits for this.
    this.syncProviders();
    void this.#watchOver(turn);
    for (const follow of this.#follows) this.#go(follow);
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
    if (this.#steps.get('lol').state !== 'failed') return this.#sessions.settled();
    clearTimeout(this.#lolAgain);
    this.#lolAgain = setTimeout(() => {
      if (turn !== this.#turn) return;
      this.#steps.retry('lol');
      void this.#prepare(turn);
    }, this.#lolAgainMs);
  }

  async #learn(turn: number): Promise<void> {
    const facts = await readFacts(this.#line);
    if (turn !== this.#turn) return;
    this.#facts = facts;
    this.#env.notes.set(FACTS, JSON.stringify(facts));
    this.#tell();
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
    if (!this.#sessions.hear(what, size)) this.#line.letGo(TOO_LOUD);
    if (what.t === 'ready') this.#ready.resolve();
    if (what.t === 'oom') this.#keeper.oom(what.name);
    if (what.t !== 'vitals') return;
    this.#vitals = { at: Date.now(), ...what.vitals };
    this.#keeper.hear(what.vitals);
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
    for (const follow of this.#follows) follow.close();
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

  setup(): void {
    this.#steps.again();
    if (this.#line.up) void this.#prepare(this.#turn);
    else this.open();
  }

  syncProviders(): void {
    if (this.#line.up) void this.#steps.providers().catch(() => undefined);
  }

  async trust(key: KeyPair): Promise<void> {
    const ran = await this.#line.run(keysScript, { args: ['trust', key.publicKey] });
    if (ran.code === 0) return;
    throw refuse(
      'box_failed',
      `Your key could not be added there: ${ran.err || 'authorized_keys cannot be written'}`,
    );
  }

  async distrust(publicKey: string, { leaving }: { readonly leaving: boolean }): Promise<void> {
    const ran = leaving
      ? await this.#line.run(keysScript, { args: ['distrust', publicKey, ''] })
      : await this.#replaced(publicKey);
    if (ran.code === 0) return;
    if (ran.code === 7) {
      throw refuse('no_new_key', 'Your new key is not on this server, so the old one stays there.');
    }
    throw refuse('box_failed', `The old key could not be taken off: ${ran.err || 'try again'}`);
  }

  /** Over a connection which the key that took its place has signed in, so it is known to work. */
  async #replaced(publicKey: string): Promise<Ran> {
    const now = this.#env.key().publicKey;
    if (now === '' || sameKey(now, publicKey)) {
      throw refuse(
        'no_new_key',
        'No other key has taken the place of this one, so it stays there.',
      );
    }
    return this.#line.runAnew(keysScript, { args: ['distrust', publicKey, now] });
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
      if (input.like === undefined) this.#remember(session.dir, session.name);
      return session;
    } catch (error) {
      if (problemIn(error)?.code === 'no_dir') this.#remember(this.#sessions.absolute(input.dir));
      throw error;
    }
  }

  /** The folder comes first from now on, or is no more when it has no name. */
  #remember(path: string, name?: string): void {
    const others = this.#recent.filter((one) => one.path !== path);
    this.#recent = [...(name === undefined ? [] : [{ path, name }]), ...others].slice(
      0,
      MOST_RECENT,
    );
    this.#env.notes.set(RECENT, JSON.stringify(this.#recent));
    this.#tell();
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

  end(session: string): Promise<void> {
    return this.#sessions.end(session);
  }

  async follow(session: string, from: number | undefined, sink: EventSink): Promise<Follow> {
    const { id } = this.#sessions.place(session);
    const giveBack = this.#share.follow();
    if (giveBack === null) {
      throw refuse('busy', 'Too many sessions are open in your pages. Close one first.');
    }
    const lost = (): void => {
      const turn = this.#turn;
      setTimeout(() => {
        if (turn === this.#turn) this.#go(follow);
      }, this.#againMs);
    };
    const left = (): void => {
      giveBack();
      this.#follows.delete(follow);
    };
    const budget = this.#share.events;
    const follow: Following = new Following(this.#line, id, from, sink, { lost, budget, left });
    try {
      await follow.connect();
    } catch (error) {
      follow.close();
      throw error;
    }
    this.#follows.add(follow);
    return follow;
  }

  #go(follow: Following): void {
    // Offline again: the next connection goes on with it.
    void follow.connect().catch(() => undefined);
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
