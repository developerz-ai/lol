// The sessions of one box. The box is the truth: what is queued, runs or has ended is read from its
// files, so a relay that starts anew, or a second one, knows as much as the one before.
import type { Session, SessionState } from '@web/protocol';
import { problemIn, refuse } from '../problem';
import type { Notes, StartSession } from './port';
import { type Front, type Meta, type Other, readMeta, type Seen, type SeenSession } from './probe';
import { parse, text } from './read';
import common from './scripts/common.sh' with { type: 'text' };
import into from './scripts/into.sh' with { type: 'text' };
import runText from './scripts/run.sh' with { type: 'text' };
import sessionScript from './scripts/session.sh' with { type: 'text' };
import confText from './scripts/tmux.conf' with { type: 'text' };
import { quote } from './ssh/command';
import type { Ran, RunOptions } from './ssh/line';
import { failed, inputLine, Talk } from './talk';
import { markOf, otherName, viewOf, viewOfOther } from './view';

const script = `run_text=${quote((into + runText).trimEnd())}
conf_text=${quote(confText.trimEnd())}
${common}${into}${sessionScript}`;

const GOAL_CHARS = 2000;
/** A run that died longer ago than this is not taken up by itself any more. */
const FRESH_MS = 7 * 24 * 60 * 60_000;
/** A session that ends this soon after the kernel killed something for memory died of that. */
const OOM_MS = 2 * 60_000;
const MAX_TRIES = 3;
/** On one box, open ones. Whoever has more closes some first. */
const MAX_SESSIONS = 200;
/** Two relays can make a few more at the same moment. So many are no sessions of ours any more. */
const TOO_MANY = 250;
const GONE = 'The server was installed anew.';
const ANEW = 'anew';

export interface SessionsEnv {
  readonly box: string;
  readonly notes: Notes;
  limit(): number;
  /** For new sessions; `null`: lol's own default. */
  model(): string | null;
  run(script: string, options: RunOptions): Promise<Ran>;
  /** So many more bytes are kept, or fewer; `false` when that is too much. */
  keep(bytes: number): boolean;
  /** The probe is to look again at once. */
  poke(): void;
  changed(session: Session): void;
  gone(id: string): void;
}

const UNFINISHED = new Set<SessionState>(['working', 'asking', 'parked']);

export class Sessions {
  readonly #env: SessionsEnv;
  #home = '/';
  /** Bytes the box said about each. */
  readonly #sizes = new Map<string, number>();
  #seen = new Map<string, SeenSession>();
  readonly #fronts = new Map<string, Front>();
  #others: readonly Other[] = [];
  /** What the page has of each, as text, so that only a change is told. */
  readonly #told = new Map<string, string>();
  /** Those a new probe has not spoken of yet; gone when it is through. */
  #unheard = new Set<string>();
  #complete = false;
  /** Of an install of the server that is no more: here to be read about and closed. */
  readonly #lost = new Set<string>();
  /** Waited on the install before this one, and is not on this one yet. */
  readonly #waiting = new Set<string>();
  /** Closed here, but maybe not yet there. */
  readonly #ending = new Set<string>();
  readonly #reviving = new Set<string>();
  /** Could not be started again: a person has to look. */
  readonly #givenUp = new Set<string>();
  #bootedAt = 0;
  #oomAt = Number.NEGATIVE_INFINITY;
  #filling = false;
  /** What is typed to the lols. */
  readonly talk: Talk;
  #count = 0;

  constructor(env: SessionsEnv) {
    this.#env = env;
    this.talk = new Talk({
      find: (id) => this.#find(id),
      run: (text, options) => env.run(text, options),
      poke: () => env.poke(),
    });
  }

  get home(): string {
    return this.#home;
  }

  list(): readonly Session[] {
    return [
      ...[...this.#seen.values()]
        .filter((seen) => !this.#ending.has(seen.id))
        .map((seen) => this.#view(seen)),
      ...this.#others.map((other) => viewOfOther(other, this.#env.box, this.#home)),
    ];
  }

  /** A new probe starts to tell everything from the beginning. */
  begin(): void {
    this.#unheard = new Set([...this.#seen.keys()].filter((id) => !this.#lost.has(id)));
    this.#complete = false;
  }

  /**
   * The server was installed anew: its files, and with them the sessions, are gone. Kept as a note,
   * as the relay may start anew too before what waited is there again.
   */
  reinstalled(): void {
    this.#env.notes.set(ANEW, 'yes');
  }

  /** The setup is through: only now is there a tmux and a lol for what waits since before. */
  settled(): void {
    const { notes } = this.#env;
    if (notes.get(ANEW) === null || !this.#complete) return;
    notes.set(ANEW, null);
    for (const id of this.#waiting) {
      const kept = readKept(notes.get(`queue.${id}`));
      if (kept === null) continue;
      void this.#make(id, kept.meta, kept.line).catch((error: unknown) =>
        this.#lose(id, kept.meta, problemIn(error)?.message ?? GONE),
      );
    }
    this.#waiting.clear();
  }

  /** `false`: it says more than can be kept of it. */
  hear(what: Seen, size = 0): boolean {
    if (what.t === 'session') {
      const more = size - (this.#sizes.get(what.id) ?? 0);
      if (!this.#sizes.has(what.id) && this.#sizes.size >= TOO_MANY) return false;
      if (!this.#env.keep(more)) return false;
      this.#sizes.set(what.id, size);
    }
    this.#take(what);
    return true;
  }

  #take(what: Seen): void {
    switch (what.t) {
      case 'home':
        this.#home = what.home;
        return;
      case 'vitals':
        // The clock of the box, to the second: two readings of it differ by a little.
        this.#bootedAt = Date.now() - what.up * 1000;
        for (const seen of this.#seen.values()) this.#revive(seen);
        return;
      case 'oom':
        this.#oomAt = Date.now();
        return;
      case 'others':
        this.#hearOthers(what.list);
        return;
      case 'gone':
        this.#drop(what.id);
        return;
      case 'front':
        if (!this.#seen.has(what.id)) return;
        this.#fronts.set(what.id, {
          dir: what.dir ?? this.#fronts.get(what.id)?.dir ?? null,
          runs: what.runs,
        });
        this.#tell(what.id);
        return;
      case 'ready':
        this.#complete = true;
        if (this.#env.notes.get(ANEW) !== null) this.#moveOn();
        else for (const id of this.#unheard) this.#drop(id);
        this.#unheard.clear();
        this.fill();
        return;
      case 'session':
        this.#unheard.delete(what.id);
        this.#reviving.delete(what.id);
        this.#lost.delete(what.id);
        this.#seen.set(what.id, what);
        if (!what.queued) this.#env.notes.set(`queue.${what.id}`, null);
        this.#revive(what); // first, so nobody is told that it ended when it goes on
        this.#tell(what.id);
        this.#tidy(what);
        this.fill();
    }
  }

  /** On a server that was installed anew: what waited goes on to wait, what ran has ended. */
  #moveOn(): void {
    for (const name of this.#env.notes.names('queue.')) {
      const id = name.slice('queue.'.length);
      const kept = readKept(this.#env.notes.get(name));
      if (kept === null || (this.#seen.has(id) && !this.#unheard.has(id))) continue;
      this.#unheard.delete(id);
      this.#waiting.add(id);
      this.#seen.set(id, {
        ...{ t: 'session', id, queued: true, live: false, code: null, tries: 0, bye: false },
        ...{ meta: kept.meta, state: null, said: null },
      });
      this.#tell(id);
    }
    for (const id of this.#unheard) {
      const meta = this.#seen.get(id)?.meta;
      if (meta !== undefined) this.#lose(id, meta, GONE);
    }
  }

  #lose(id: string, meta: Meta, said: string): void {
    this.#env.notes.set(`queue.${id}`, null);
    this.#lost.add(id);
    const state = this.#seen.get(id)?.state ?? null;
    this.#seen.set(id, {
      ...{ t: 'session', id, queued: false, live: false, code: null, tries: 0, bye: true },
      ...{ meta, state, said },
    });
    this.#tell(id);
  }

  #hearOthers(others: readonly Other[]): void {
    const before = this.#others;
    this.#others = others;
    for (const other of others) {
      const session = viewOfOther(other, this.#env.box, this.#home);
      this.#tellOnce(session);
    }
    for (const { name, path, created, cmd } of before) {
      if (others.some((other) => other.name === name)) continue;
      const { id } = viewOfOther({ name, path, created, cmd }, this.#env.box, this.#home);
      this.#told.delete(id);
      this.#env.gone(id);
    }
  }

  #view(seen: SeenSession): Session {
    const { box, notes } = this.#env;
    // Until the probe has seen it again.
    const now = this.#reviving.has(seen.id) ? { ...seen, live: true, state: null } : seen;
    return viewOf(now, {
      box,
      home: this.#home,
      note: notes.get(`note.${seen.id}`),
      mark: notes.get(`seen.${seen.id}`),
      front: this.#fronts.get(seen.id),
    });
  }

  #tell(id: string): void {
    const seen = this.#seen.get(id);
    if (seen !== undefined && !this.#ending.has(id)) this.#tellOnce(this.#view(seen));
  }

  #tellOnce(session: Session): void {
    const now = JSON.stringify(session);
    if (this.#told.get(session.id) === now) return;
    this.#told.set(session.id, now);
    this.#env.changed(session);
  }

  #drop(id: string): void {
    const { box, notes } = this.#env;
    this.#seen.delete(id);
    this.#fronts.delete(id);
    this.#env.keep(-(this.#sizes.get(id) ?? 0));
    this.#sizes.delete(id);
    this.talk.forget(id);
    this.#givenUp.delete(id);
    notes.set(`note.${id}`, null);
    notes.set(`seen.${id}`, null);
    notes.set(`queue.${id}`, null);
    this.#lost.delete(id);
    if (this.#told.delete(`${box}.${id}`)) this.#env.gone(`${box}.${id}`);
  }

  /** Why its process went, in a sentence. */
  #cause(seen: SeenSession): string {
    const last = seen.state === null ? seen.meta.created : seen.state.changed_at * 1000;
    if (last < this.#bootedAt) return 'The server was restarted.';
    if (Date.now() - this.#oomAt < OOM_MS) return 'The server ran out of memory.';
    return 'lol was cut off in the middle of its work.';
  }

  /** lol that died with work left goes on by itself. */
  #revive(seen: SeenSession): void {
    const { state, meta, id } = seen;
    if (!this.#complete || this.#bootedAt === 0 || seen.live || seen.queued || seen.bye) return;
    if (meta.kind !== 'lol' || this.#reviving.has(id) || this.#ending.has(id)) return;
    if (this.#givenUp.has(id)) return;
    // Killed before it had said anything, but with something to do.
    const early = state === null && seen.code === null && meta.goal !== null;
    if (!early && (state === null || !UNFINISHED.has(state.state))) return;
    const since = state === null ? meta.created : state.changed_at * 1000;
    if (Date.now() - since > FRESH_MS) return;
    if (seen.tries >= MAX_TRIES) {
      this.#note(id, `${this.#cause(seen)} It went on by itself ${MAX_TRIES} times before.`);
      return;
    }
    this.#reviving.add(id);
    this.#note(id, `${this.#cause(seen)} It goes on by itself.`);
    void this.#script('resume', id, state?.session ?? '', 'yes', String(this.#env.limit()))
      .catch((error: unknown) => {
        const why = problemIn(error);
        this.#reviving.delete(id);
        if (why?.code === 'offline') return; // the next connection looks at it again
        this.#givenUp.add(id);
        this.#note(id, `${this.#cause(seen)} It could not go on: ${why?.message ?? 'no answer'}`);
      })
      .finally(() => this.#env.poke());
  }

  #note(id: string, words: string): void {
    if (this.#env.notes.get(`note.${id}`) === words) return;
    this.#env.notes.set(`note.${id}`, words);
    this.#tell(id);
  }

  /** What the user has left by hand is off the list, unless there is something to read. */
  #tidy(seen: SeenSession): void {
    if (seen.live || seen.queued || seen.said !== null || !this.#complete) return;
    const state = seen.state?.state;
    const over = seen.meta.kind === 'shell' || (seen.bye && (state === 'idle' || state === 'done'));
    if (over) void this.end(`${this.#env.box}.${seen.id}`).catch(() => undefined);
  }

  /** Starts what waits when there is room. The box counts again, under its lock. */
  fill(): void {
    if (this.#filling || !this.#complete) return;
    const lols = [...this.#seen.values()].filter((seen) => seen.meta.kind === 'lol');
    const waits = lols.some(
      ({ queued, id }) => queued && !this.#ending.has(id) && !this.#waiting.has(id),
    );
    const busy = lols.filter(
      (seen) => seen.live && (seen.state === null || seen.state.state === 'working'),
    ).length;
    if (!waits || busy >= this.#env.limit()) return;
    this.#filling = true;
    void this.#script('fill', String(this.#env.limit()))
      .catch(() => undefined) // offline: the next probe starts this again
      .finally(() => {
        this.#filling = false;
        this.#env.poke();
      });
  }

  async #script(...args: readonly string[]): Promise<Ran> {
    const ran = await this.#env.run(script, { args, timeoutMs: 180_000 });
    if (ran.code !== 0) throw failed(ran);
    return ran;
  }

  /** The session of this box that `id` names, one of ours. */
  #find(id: string): SeenSession {
    const local = id.slice(id.indexOf('.') + 1);
    const seen = this.#seen.get(local);
    if (seen !== undefined && !this.#ending.has(local)) return seen;
    if (otherName(local) !== null) {
      throw refuse('not_ours', 'This one was not started by lol. It can only be looked at.');
    }
    throw refuse('not_found', 'This session is not there any more.');
  }

  /** What its terminal is attached to: a session of `tmux -L lol`, or one of the user's own. */
  tmux(id: string): { readonly name: string; readonly ours: boolean } {
    const local = id.slice(id.indexOf('.') + 1);
    const name = otherName(local);
    if (name !== null && this.#others.some((other) => other.name === name)) {
      return { name, ours: false };
    }
    const seen = this.#find(id);
    if (seen.queued) throw refuse('not_started', 'It waits in the queue and has no terminal yet.');
    if (!seen.live) throw refuse('not_running', 'Its terminal is gone.', 'Resume it, or close it.');
    return { name: seen.id, ours: true };
  }

  /** The directory of its files under `~/.lol/web`, and the folder it works in. */
  place(id: string): { readonly id: string; readonly dir: string } {
    const seen = this.#find(id);
    return { id: seen.id, dir: seen.meta.dir };
  }

  absolute(dir: string): string {
    const path = dir === '~' || dir.startsWith('~/') ? this.#home + dir.slice(1) : dir;
    if (!path.startsWith('/')) throw refuse('invalid', 'The folder needs its whole path.');
    return path.length > 1 ? path.replace(/\/+$/, '') : path;
  }

  /** Rises with time, so the queue is in order: the box sorts by name. */
  #newId(): string {
    this.#count = (this.#count + 1) % 1296;
    const random = crypto.getRandomValues(new Uint32Array(1))[0] ?? 0;
    const tail = (random % 1_679_616).toString(36).padStart(4, '0');
    return `${Date.now().toString(36)}${this.#count.toString(36).padStart(2, '0')}${tail}`;
  }

  async start(input: StartSession): Promise<Session> {
    const { kind } = input;
    if (this.#seen.size >= MAX_SESSIONS) {
      throw refuse('too_many', `There are ${MAX_SESSIONS} sessions here. Close some first.`);
    }
    const line = input.line?.trim() ? input.line : undefined;
    const dir = this.absolute(input.dir);
    const first = line === undefined ? '' : inputLine({ t: 'line', text: line });
    const model = kind === 'lol' ? (input.model ?? this.#env.model()) : null;
    const meta: Meta = {
      v: 1,
      kind,
      dir,
      beside: input.beside === undefined ? null : this.#lolOf(input.beside),
      goal: line?.slice(0, GOAL_CHARS) ?? null,
      model,
      created: Date.now(),
    };
    return this.#make(this.#newId(), meta, first, this.#near(input.like));
  }

  /** What a shell opened beside this one stands beside: it goes with a lol, not with a shell. */
  #lolOf(id: string): string | null {
    const { id: local, meta } = this.#find(id);
    return meta.kind === 'shell' ? meta.beside : local;
  }

  /** A session as session.sh wants it named, to begin where that one is. */
  #near(like: string | undefined): string {
    if (like === undefined) return '';
    const name = otherName(like.slice(like.indexOf('.') + 1));
    return name === null ? this.#find(like).id : `x-${name}`;
  }

  async #make(id: string, meta: Meta, line: string, like = ''): Promise<Session> {
    const { kind, dir, model, ...rest } = meta;
    const limit = String(this.#env.limit());
    const about = JSON.stringify({ ...rest, kind, model });
    const ran = await this.#script('new', id, kind, dir, model ?? '', about, line, limit, like);
    const made = { ...meta, dir: ran.out.slice(ran.out.indexOf('\n') + 1) };
    const session = this.#after(id, made, ran);
    // Kept here as well while it waits, so it waits on also when the server is installed anew.
    if (session.state === 'queued') {
      this.#env.notes.set(`queue.${id}`, JSON.stringify({ meta: made, line }));
    }
    return session;
  }

  /** The session as it is after a start: the probe confirms it a moment later. */
  #after(id: string, meta: Meta, ran: Ran): Session {
    const queued = ran.out.startsWith('queued');
    const said = ran.err === '' ? null : ran.err;
    const known = this.#seen.get(id);
    // The probe may have been quicker, and then it knows better.
    if (known === undefined || (!known.live && !known.queued) || known.queued !== queued) {
      this.#seen.set(id, {
        t: 'session',
        id,
        queued,
        live: !queued && said === null,
        code: said === null ? null : 125,
        tries: 0,
        bye: false,
        meta,
        state: null,
        said,
      });
    }
    this.#env.poke();
    this.#tell(id);
    return this.#view(this.#seen.get(id) as SeenSession);
  }

  async resume(id: string): Promise<Session> {
    const seen = this.#find(id);
    if (seen.meta.kind === 'shell') {
      throw refuse('invalid', 'A plain terminal cannot be resumed. Open a new one.');
    }
    if (seen.live) return this.#view(seen);
    if (this.#lost.has(seen.id)) throw refuse('not_found', GONE, 'Start a new one.');
    if (this.#waiting.has(seen.id)) {
      throw refuse('not_started', 'The server is being set up. It starts by itself after that.');
    }
    this.#env.notes.set(`note.${seen.id}`, null);
    this.#givenUp.delete(seen.id);
    const lol = seen.state?.session ?? '';
    const ran = await this.#script('resume', seen.id, lol, 'no', String(this.#env.limit()));
    return this.#after(seen.id, seen.meta, ran);
  }

  seen(id: string): void {
    const seen = this.#find(id);
    this.#env.notes.set(`seen.${seen.id}`, markOf(this.#view(seen)));
    this.#tell(seen.id);
  }

  /** Off the list at once; the shells opened beside it go with it. */
  async end(id: string): Promise<void> {
    const seen = this.#find(id);
    const beside = [...this.#seen.values()].filter((other) => other.meta.beside === seen.id);
    await Promise.all([seen, ...beside].map((each) => this.#end(each.id)));
  }

  async #end(id: string): Promise<void> {
    if (this.#ending.has(id)) return;
    this.#ending.add(id);
    if (this.#told.delete(`${this.#env.box}.${id}`)) this.#env.gone(`${this.#env.box}.${id}`);
    try {
      if (!this.#lost.has(id) && !this.#waiting.delete(id))
        await this.#script('end', id, String(this.#env.limit()));
      this.#drop(id);
    } catch (error) {
      this.#ending.delete(id);
      this.#tell(id); // it is still there, so it is on the list again
      throw error;
    }
    this.#ending.delete(id);
    this.#env.poke();
  }
}

const readKept = (note: string | null): { readonly meta: Meta; readonly line: string } | null => {
  const kept = parse(note ?? '');
  const meta = readMeta(kept?.meta);
  const line = text(kept?.line);
  return meta === null || line === null ? null : { meta, line };
};
