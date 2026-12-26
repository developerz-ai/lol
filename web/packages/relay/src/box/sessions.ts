// The sessions of one box. The box is the truth: what is queued, runs or has ended is read from its
// files, so a relay that starts anew, or a second one, knows as much as the one before.
import type { Session, SessionState } from '@web/protocol';
import { problemIn, refuse } from '../problem';
import { Tally } from './bounds';
import { absolute, folderIn, nameLike, newId, newMeta } from './new-session';
import { Others } from './others';
import type { Notes, StartSession } from './port';
import type { Front, Meta, Seen, SeenSession } from './probe';
import common from './scripts/common.sh' with { type: 'text' };
import into from './scripts/into.sh' with { type: 'text' };
import runText from './scripts/run.sh' with { type: 'text' };
import sessionScript from './scripts/session.sh' with { type: 'text' };
import confText from './scripts/tmux.conf' with { type: 'text' };
import { quote } from './ssh/command';
import type { Ran, RunOptions } from './ssh/line';
import { failed, inputLine, Talk } from './talk';
import { markOf, OOM_WORDS, otherName, viewOf } from './view';
import { Waiting } from './waiting';

const script = `run_text=${quote((into + runText).trimEnd())}
conf_text=${quote(confText.trimEnd())}
${common}${into}${sessionScript}`;

/** A run that died longer ago than this is not taken up by itself any more. */
const FRESH_MS = 7 * 24 * 60 * 60_000;
/** A session that ends this soon after the kernel killed something for memory died of that. */
const OOM_MS = 2 * 60_000;
const MAX_TRIES = 3;
/** On one box, open ones. Whoever has more closes some first. */
const MAX_SESSIONS = 200;
/** Two relays can make a few more at the same moment. So many are no sessions of ours any more. */
const TOO_MANY = 250;
/** Bytes a start answers with at most: its folder, and why it did not begin. */
const ANSWER = 8 * 1024;
const GONE = 'The server was installed anew.';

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
  readonly #kept: Waiting;
  #home = '/';
  readonly #tally: Tally;
  #seen = new Map<string, SeenSession>();
  readonly #fronts = new Map<string, Front>();
  /** Of the user's own tmux. */
  readonly #others: Others;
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
  #oom = { at: Number.NEGATIVE_INFINITY, words: '' };
  #filling = false;
  /** What is typed to the lols. */
  readonly talk: Talk;

  constructor(env: SessionsEnv) {
    this.#env = env;
    this.#kept = new Waiting(env.notes);
    this.#tally = new Tally((bytes) => env.keep(bytes));
    this.#others = new Others({
      box: env.box,
      home: () => this.#home,
      changed: (session) => this.#tellOnce(session),
      gone: (id) => void (this.#told.delete(id) && env.gone(id)),
      end: (name, began) => this.#script('end-other', name, String(began)),
    });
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
      ...this.#others.list(),
    ];
  }

  /** A new probe starts to tell everything from the beginning. */
  begin(): void {
    this.#unheard = new Set([...this.#seen.keys()].filter((id) => !this.#lost.has(id)));
    this.#complete = false;
    this.#others.begin();
  }

  /** The server was installed anew: its files, and with them the sessions, are gone. */
  reinstalled(): void {
    this.#kept.anew = true;
  }

  /** Before the first look at a server: the shells that ended with a restart of it are there again. */
  async again(): Promise<void> {
    await this.#script('again');
  }

  /** The setup is through: only now is there a tmux and a lol for what waits since before. */
  settled(): void {
    if (!this.#kept.anew || !this.#complete) return;
    this.#kept.anew = false;
    for (const id of this.#waiting) {
      const kept = this.#kept.get(id);
      if (kept === null) continue;
      void this.#make(id, kept.meta, kept.line).catch((error: unknown) =>
        this.#lose(id, kept.meta, problemIn(error)?.message ?? GONE),
      );
    }
    this.#waiting.clear();
  }

  /** `false`: it says more than can be kept of it. */
  hear(what: Seen, size = 0): boolean {
    const known = 'id' in what && this.#seen.has(what.id);
    if (what.t === 'session') {
      if (!known && this.#seen.size >= TOO_MANY) return false;
      if (!this.#tally.set(what.id, size)) return false;
    }
    if (what.t === 'front' && known && !this.#tally.set(`front ${what.id}`, size)) return false;
    if (what.t === 'others' && !this.#tally.set('others of the user', size)) return false;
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
        this.fill(); // what could not begin, on a full disk for one, may by now
        return;
      case 'oom':
        this.#oom = { at: Date.now(), words: OOM_WORDS[`${what.capped}`] };
        return;
      case 'others':
        this.#others.hear(what.list);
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
        if (this.#kept.anew) this.#moveOn();
        else for (const id of this.#unheard) this.#drop(id);
        this.#unheard.clear();
        this.fill();
        return;
      case 'session':
        this.#unheard.delete(what.id);
        this.#reviving.delete(what.id);
        this.#lost.delete(what.id);
        this.#seen.set(what.id, what);
        if (!what.queued) this.#kept.drop(what.id);
        this.#revive(what); // first, so nobody is told that it ended when it goes on
        this.#tell(what.id);
        this.#tidy(what);
        this.fill();
    }
  }

  /** On a server that was installed anew: what waited goes on to wait, what ran has ended. */
  #moveOn(): void {
    for (const [id, kept] of this.#kept.all()) {
      if (this.#seen.has(id) && !this.#unheard.has(id)) continue;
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
    this.#kept.drop(id);
    this.#lost.add(id);
    const state = this.#seen.get(id)?.state ?? null;
    this.#seen.set(id, {
      ...{ t: 'session', id, queued: false, live: false, code: null, tries: 0, bye: true },
      ...{ meta, state, said },
    });
    this.#tell(id);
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
    this.#tally.drop(id);
    this.#tally.drop(`front ${id}`);
    this.talk.forget(id);
    this.#givenUp.delete(id);
    notes.set(`note.${id}`, null);
    notes.set(`seen.${id}`, null);
    this.#kept.drop(id);
    this.#lost.delete(id);
    if (this.#told.delete(`${box}.${id}`)) this.#env.gone(`${box}.${id}`);
  }

  /** Why its process went, in a sentence. */
  #cause(seen: SeenSession): string {
    const last = seen.state === null ? seen.meta.created : seen.state.changed_at * 1000;
    if (last < this.#bootedAt) return 'The server was restarted.';
    if (Date.now() - this.#oom.at < OOM_MS) return this.#oom.words;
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
    if (over) void this.#end(seen.id, 'yes').catch(() => undefined);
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
      throw refuse(
        'not_ours',
        'This terminal was not started from here: it can be used and closed.',
      );
    }
    throw refuse('not_found', 'This session is not there any more.');
  }

  /** What its terminal is attached to: a session of `tmux -L lol`, or one of the user's own. */
  tmux(id: string): { readonly name: string; readonly ours: boolean } {
    const local = id.slice(id.indexOf('.') + 1);
    const name = otherName(local);
    if (name !== null) return this.#others.tmux(name);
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

  async start(input: StartSession): Promise<Session> {
    if (this.#seen.size >= MAX_SESSIONS) {
      throw refuse('too_many', `There are ${MAX_SESSIONS} sessions here. Close some first.`);
    }
    const line = input.line?.trim() ? input.line : undefined;
    const first = line === undefined ? '' : inputLine({ t: 'line', text: line });
    const meta = newMeta(
      { kind: input.kind, dir: absolute(input.dir, this.#home), ...(line ? { line } : {}) },
      {
        beside: input.beside === undefined ? null : this.#lolOf(input.beside),
        model: input.model ?? this.#env.model(),
      },
    );
    const like = nameLike(input.like, (id) => this.#seen.has(id));
    return this.#make(newId(), meta, first, like);
  }

  /** What a shell opened beside this one stands beside: it goes with a lol, not with a shell. */
  #lolOf(id: string): string | null {
    const { id: local, meta } = this.#find(id);
    return meta.kind === 'shell' ? meta.beside : local;
  }

  async #make(id: string, meta: Meta, line: string, like = ''): Promise<Session> {
    const { kind, dir, model, ...rest } = meta;
    const limit = String(this.#env.limit());
    const about = JSON.stringify({ ...rest, kind, model });
    if (!this.#tally.set(id, about.length + ANSWER)) {
      throw refuse('too_many', 'Your servers have too much to say already. Close some sessions.');
    }
    let ran: Ran;
    try {
      ran = await this.#script('new', id, kind, dir, model ?? '', about, line, limit, like);
    } catch (error) {
      if (!this.#seen.has(id)) this.#tally.drop(id);
      throw error;
    }
    const made = { ...meta, dir: folderIn(ran.out) ?? dir };
    const session = this.#after(id, made, ran);
    // Kept here as well while it waits, so it waits on also when the server is installed anew.
    if (session.state === 'queued') {
      this.#kept.keep(id, { meta: made, line });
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
  async end(id: string, startedAt?: number): Promise<void> {
    const theirs = otherName(id.slice(id.indexOf('.') + 1));
    if (theirs !== null) return this.#others.end(theirs, startedAt);
    const seen = this.#find(id);
    const beside = [...this.#seen.values()].filter((other) => other.meta.beside === seen.id);
    await Promise.all([seen, ...beside].map((each) => this.#end(each.id)));
  }

  async #end(id: string, byItself = ''): Promise<void> {
    if (this.#ending.has(id)) return;
    this.#ending.add(id);
    if (this.#told.delete(`${this.#env.box}.${id}`)) this.#env.gone(`${this.#env.box}.${id}`);
    try {
      if (!this.#lost.has(id) && !this.#waiting.delete(id))
        await this.#script('end', id, String(this.#env.limit()), byItself);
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
