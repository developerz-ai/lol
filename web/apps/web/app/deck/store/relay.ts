// One relay in the deck: its connection, what it said last, its followers and terminals.
import type {
  Box,
  Defaults,
  Me,
  Problem,
  Provider,
  Push,
  RelayInfo,
  Sample,
  Session,
  Snapshot,
  SshKey,
  Vitals,
} from '@web/protocol';
import type { Host } from './browser';
import type { KeptRelay } from './cache';
import { type Access, Connection, type OwnCode } from './connection';
import { Followers } from './follow';
import { boxIn, deckId, sessionIn, wireId } from './ids';
import { createCell, type Table } from './table';
import { Terminals } from './terminals';
import type { DeckId, HubRelay, RelayLink, RelayState } from './types';

export interface Tables {
  readonly boxes: Table<Box>;
  readonly vitals: Table<Vitals>;
  readonly history: Table<readonly Sample[]>;
  readonly sessions: Table<Session>;
}

export interface RelayInput {
  readonly relay: HubRelay;
  readonly kept?: KeptRelay | undefined;
  readonly host: Host;
  readonly tables: Tables;
  readonly access: () => Promise<Access>;
  readonly words: (code: OwnCode, address: string) => Problem;
  /** Something worth keeping for the next visit. */
  readonly changed: () => void;
  /** Boxes somebody looks at, as the relay knows them. */
  readonly watched: () => readonly string[];
  /** Sessions in front of somebody, the same way. */
  readonly looked: () => readonly string[];
}

/** Twenty minutes, as the relay keeps them, whatever the pace they come at. */
const HISTORY_MS = 20 * 60_000;

const partOf = (meter: { readonly used: number; readonly total: number }): number =>
  meter.total > 0 ? (meter.used / meter.total) * 100 : 0;

const sampleOf = (vitals: Vitals): Sample => ({
  at: vitals.at,
  cpu: vitals.cpu,
  mem: partOf(vitals.mem),
  rx: vitals.net.rx,
  tx: vitals.net.tx,
});

export class Relay implements RelayLink {
  readonly id: string;
  readonly address: string;
  readonly connection: Connection;
  readonly followers: Followers;
  readonly terminals: Terminals;

  readonly #in: RelayInput;
  readonly #name;
  readonly #state;
  readonly #why;
  readonly #seenAt;
  readonly #info;
  readonly #key;
  readonly #providers;
  readonly #defaults;
  readonly #failed;
  /** As the relay sent them, by its own ids: what is kept for the next visit. */
  readonly #boxes = new Map<string, Box>();
  readonly #sessions = new Map<string, Session>();
  /** Sessions this relay has not spoken of since it began, of servers it has yet to look at. */
  readonly #unsure = new Set<string>();
  #kept: { readonly name: string; readonly info: RelayInfo | null; readonly seenAt: number | null };
  me: Me | undefined;

  constructor(input: RelayInput) {
    this.#in = input;
    const { relay, kept } = input;
    this.id = relay.id;
    this.address = relay.address;
    this.#kept = { name: relay.name, info: kept?.info ?? null, seenAt: kept?.seenAt ?? null };
    this.#name = createCell<string>(relay.name);
    this.#state = createCell<RelayState>('connecting');
    this.#why = createCell<Problem | undefined>(undefined);
    this.#seenAt = createCell<number | null>(this.#kept.seenAt);
    this.#info = createCell<RelayInfo | undefined>(kept?.info ?? undefined);
    this.#key = createCell<SshKey | undefined>(undefined);
    this.#providers = createCell<readonly Provider[]>([]);
    this.#defaults = createCell<Defaults | undefined>(undefined);
    this.#failed = createCell<{ readonly url: string; readonly why: Problem } | undefined>(
      undefined,
    );
    for (const box of kept?.boxes ?? []) this.#putBox(box);
    for (const session of kept?.sessions ?? []) this.#putSession(session);

    this.connection = new Connection({
      address: relay.address,
      host: input.host,
      access: input.access,
      words: (code) => input.words(code, relay.address),
      admits: (info) => this.#stranger(info),
      on: {
        state: (state, why) => this.#become(state, why),
        snapshot: (snapshot) => this.#welcome(snapshot),
        push: (push) => this.#hear(push),
        term: (term, data) => this.terminals.data(term, data),
      },
    });
    const { connection } = this;
    const online = (session: DeckId): boolean =>
      this.#knows(session) && connection.online && !this.#resting;
    this.followers = new Followers({
      online,
      open: (session, from) =>
        connection.call('session.open', {
          session: wireId(session),
          ...(from === undefined ? {} : { from }),
        }),
      leave: (session) =>
        void connection.call('session.leave', { session: wireId(session) }).catch(quiet),
    });
    this.terminals = new Terminals({
      online,
      open: (session, cols, rows) =>
        connection.call('term.open', { session: wireId(session), cols, rows }),
      size: (term, cols, rows) =>
        void connection.call('term.size', { term, cols, rows }).catch(quiet),
      seen: async (term, bytes) => {
        await connection.call('term.seen', { term, bytes });
      },
      close: (term) => void connection.call('term.close', { term }).catch(quiet),
      send: (term, data) => connection.sendTerm(term, data),
    });
  }

  get name(): string {
    return this.#name.read();
  }
  state = (): RelayState => this.#state.read();
  why = (): Problem | undefined => this.#why.read();
  seenAt = (): number | null => this.#seenAt.read();
  info = (): RelayInfo | undefined => this.#info.read();
  key = (): SshKey | undefined => this.#key.read();
  providers = (): readonly Provider[] => this.#providers.read();
  defaults = (): Defaults | undefined => this.#defaults.read();
  providerFailed = (): { readonly url: string; readonly why: Problem } | undefined =>
    this.#failed.read();
  retry = (): void => this.connection.start();

  /**
   * An address can get another owner: the one that belongs to a public IP has whoever rents it.
   * So the first id a relay had here is kept, and another one is taken only when somebody says so.
   * What it was told until then, the greeting with a token for this address, cannot be helped.
   */
  #stranger(info: RelayInfo): Problem | undefined {
    const known = this.#kept.info?.id;
    if (known === undefined || info.id === known || info.id === this.#accepted) return undefined;
    return { ...this.#in.words('relay_changed', this.address), seen: info.id };
  }
  #accepted: string | undefined;

  accept = (): void => {
    const why = this.#why.read();
    if (why?.code !== 'relay_changed') return;
    // Only the one that was there when it was asked: a third is a stranger again.
    this.#accepted = why.seen;
    this.retry();
  };

  /** Signs in anew; answers why not, or nothing when it is in. */
  joined(how: {
    readonly password?: string | undefined;
    readonly access: Access;
  }): Promise<Problem | undefined> {
    return new Promise((done) => {
      this.#settled = done;
      this.connection.start(how);
    });
  }
  #settled: ((why: Problem | undefined) => void) | undefined;

  rename(name: string): void {
    this.#kept = { ...this.#kept, name };
    this.#name.write(name);
  }

  /** Answers to `provider.set` and the like, which come without a push of their own. */
  setProviders(change: (all: readonly Provider[]) => readonly Provider[]): void {
    this.#provided = change(this.#provided);
    this.#providers.write(this.#provided);
  }
  #provided: readonly Provider[] = [];

  setKey(key: SshKey): void {
    this.#key.write(key);
  }

  setDefaults(defaults: Defaults): void {
    this.#defaults.write(defaults);
  }

  putBox(box: Box): void {
    this.#putBox(box);
    this.#in.changed();
  }

  putSession(session: Session): void {
    const again = this.#unsure.has(session.id);
    this.#putSession(session);
    this.#in.changed();
    if (!again) return;
    this.followers.reopen(deckId(this.id, session.id));
    this.terminals.reopen();
  }

  dropBox(id: string): void {
    if (!this.#boxes.delete(id)) return;
    const at = deckId(this.id, id);
    this.#in.tables.boxes.drop(at);
    this.#in.tables.vitals.drop(at);
    this.#in.tables.history.drop(at);
    this.#sure(id);
    this.#in.changed();
  }

  dropSession(id: string): void {
    this.#unsure.delete(id);
    if (!this.#sessions.delete(id)) return;
    this.#in.tables.sessions.drop(deckId(this.id, id));
    this.#in.changed();
  }

  /** What the next visit starts with. */
  keep(): KeptRelay {
    return {
      id: this.id,
      address: this.address,
      name: this.#kept.name,
      info: this.#kept.info,
      seenAt: this.#kept.seenAt,
      boxes: [...this.#boxes.values()].map((box) => {
        const vitals = this.#in.tables.vitals.peek(deckId(this.id, box.id));
        return vitals === undefined ? box : { ...box, vitals };
      }),
      sessions: [...this.#sessions.values()],
    };
  }

  /** Not a relay of this page any more. */
  stop(): void {
    this.connection.stop();
    for (const id of [...this.#sessions.keys()]) this.dropSession(id);
    for (const id of [...this.#boxes.keys()]) this.dropBox(id);
  }

  /**
   * Nobody has looked for a while: lets go of what is open, so that the relay sends its messages
   * to the phone again, and takes it up where it was when somebody does.
   */
  rest(resting: boolean): void {
    if (this.#resting === resting) return;
    if (resting) {
      this.followers.leave();
      this.terminals.leave();
    }
    this.#resting = resting;
    if (!resting && this.connection.online) this.#takeUp();
  }
  #resting = false;

  #takeUp(): void {
    this.followers.reopen();
    this.terminals.reopen();
  }

  sendWatched(): void {
    if (!this.connection.online) return;
    void this.connection.call('box.watch', { boxes: this.#in.watched() }).catch(quiet);
  }

  sendLooked(): void {
    if (!this.connection.online) return;
    // An older relay does not know this, and takes what is open for what is looked at.
    void this.connection.call('session.look', { sessions: this.#in.looked() }).catch(quiet);
  }

  /** Asked for one it has yet to read, a relay would say that there is none. */
  #knows(id: string): boolean {
    return id.startsWith(`${this.id}/`) && !this.#unsure.has(wireId(id));
  }

  #become(state: RelayState, why?: Problem): void {
    if (state !== 'online') this.terminals.lost();
    this.#why.write(why);
    this.#state.write(state);
    this.#settled?.(why);
    this.#settled = undefined;
  }

  #seen(): void {
    const at = this.#in.host.now();
    this.#kept = { ...this.#kept, seenAt: at };
    this.#seenAt.write(at);
  }

  #putBox(box: Box): void {
    this.#boxes.set(box.id, box);
    const mine = boxIn(this.id, box);
    this.#in.tables.boxes.put(mine.id, mine);
    if (box.vitals !== undefined) this.#putVitals(mine.id, box.vitals);
  }

  #putVitals(id: string, vitals: Vitals): void {
    const { tables } = this.#in;
    if (tables.vitals.peek(id)?.at === vitals.at) return;
    tables.vitals.put(id, vitals);
    this.#putSamples(id, [...(tables.history.peek(id) ?? []), sampleOf(vitals)]);
  }

  #putSamples(id: string, samples: readonly Sample[]): void {
    const since = (samples.at(-1)?.at ?? 0) - HISTORY_MS;
    this.#in.tables.history.put(
      id,
      samples.filter((sample) => sample.at >= since),
    );
  }

  /** What the relay saw before this page was open, in front of what the page saw itself. */
  async loadHistory(id: string): Promise<void> {
    const at = deckId(this.id, id);
    const samples = await this.connection.call('box.history', { box: id });
    const last = samples.at(-1)?.at ?? 0;
    const own = (this.#in.tables.history.peek(at) ?? []).filter((sample) => sample.at > last);
    if (this.#boxes.has(id)) this.#putSamples(at, [...samples, ...own]);
  }

  #putSession(session: Session): void {
    this.#unsure.delete(session.id);
    this.#sessions.set(session.id, session);
    const mine = sessionIn(this.id, session);
    this.#in.tables.sessions.put(mine.id, mine);
  }

  #welcome(snapshot: Snapshot): void {
    const boxes = new Set(snapshot.boxes.map((box) => box.id));
    const sessions = new Set(snapshot.sessions.map((session) => session.id));
    for (const id of [...this.#boxes.keys()]) if (!boxes.has(id)) this.dropBox(id);
    // One that was just started knows its servers before their sessions, and those go on.
    const unread = new Set(
      snapshot.boxes.filter(({ state }) => state !== 'online').map(({ id }) => id),
    );
    for (const { id, box } of [...this.#sessions.values()]) {
      if (sessions.has(id)) continue;
      if (unread.has(box)) this.#unsure.add(id);
      else this.dropSession(id);
    }
    for (const box of snapshot.boxes) this.#putBox(box);
    for (const session of snapshot.sessions) this.#putSession(session);
    this.me = snapshot.me;
    this.#kept = { ...this.#kept, info: snapshot.relay };
    this.#info.write(snapshot.relay);
    this.setKey(snapshot.key);
    this.setProviders(() => snapshot.providers);
    this.setDefaults(snapshot.defaults);
    this.#seen();
    this.#in.changed();
    // The state says `online` right after this; what was open goes on then.
    queueMicrotask(() => {
      this.sendWatched();
      this.sendLooked();
      this.#takeUp();
    });
  }

  /**
   * A look at a server that is online told its sessions first: what was not told by now is over.
   * Not when it becomes online: an older relay says that before it has read them.
   */
  #sure(box: string): void {
    for (const id of [...this.#unsure]) {
      if (this.#sessions.get(id)?.box === box) this.dropSession(id);
    }
  }

  #hear(push: Push): void {
    switch (push.t) {
      case 'box': {
        const before = this.#boxes.get(push.box.id)?.state;
        this.putBox(push.box);
        if (push.box.state === 'online' && before !== 'online') this.followers.retry();
        break;
      }
      case 'box.gone':
        this.dropBox(push.box);
        break;
      case 'vitals':
        this.#putVitals(deckId(this.id, push.box), push.vitals);
        if (this.#boxes.get(push.box)?.state === 'online') this.#sure(push.box);
        this.#seen();
        break;
      case 'session':
        this.putSession(push.session);
        break;
      case 'session.gone':
        this.dropSession(push.session);
        break;
      case 'events':
        this.followers.hear(deckId(this.id, push.session), push);
        break;
      case 'term.end':
        this.terminals.end(push.term, push.why, push.code);
        break;
      case 'provider':
        this.#failed.write(undefined);
        this.setProviders((all) => [
          ...all.filter((each) => each.name !== push.provider.name),
          push.provider,
        ]);
        break;
      case 'provider.gone':
        this.setProviders((all) => all.filter((each) => each.name !== push.name));
        break;
      case 'provider.failed':
        this.#failed.write({ url: push.url, why: push.why });
        break;
    }
  }
}

/** For what nobody waits on: a lost connection says so by itself. */
export const quiet = (): void => undefined;
