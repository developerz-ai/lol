// One member while the relay runs: a host per box, the pages connected, and what flows between.
import type { Box, Me, Millis, Push, Sample, Session, Snapshot, SshKey } from '@web/protocol';
import type { BoxEnv, BoxHost, BoxSpec, KeyPair, Ssh } from './box/port';
import { Budget } from './budget';
import { History } from './history';
import { type Notifier, needsYou, noticeOf } from './notify';
import type { Page } from './page';
import { Pages } from './pages';
import { problemIn, refuse } from './problem';
import { ProviderDesk, type ProviderDeskParts } from './providers/desk';
import type { Dial } from './reach';
import type { MemberStore } from './store/member-store';
import { type Turns, turns } from './turns';
import type { Uploads } from './uploads';
import { span, wayOf } from './ways';

export interface MemberParts {
  readonly ssh: Ssh;
  readonly dial: Dial;
  readonly notifier: Notifier;
  readonly uploads: Uploads;
  readonly log: (line: string, thrown?: unknown) => void;
  readonly providers: Omit<ProviderDeskParts, 'store' | 'push' | 'changed'>;
}

/** Enough for a team's whole fleet, and a bound on what one member can make the relay hold. */
const MOST_BOXES = 100;
const DEFAULT_LIMIT = 2;
/** What their pages may send: the largest paste twice, then far more than anybody types. */
const SENT_AT_ONCE = 2 * 1024 * 1024;
const SENT_A_SECOND = 256 * 1024;
/** Closed, reloaded, or gone elsewhere: what a browser says of a page that nobody lost. */
const LEFT: ReadonlySet<number> = new Set([1000, 1001, 1005]);
/** A box that hangs does not hold up a new key, or a goodbye. */
const KEYS_WITHIN = 5_000;
/** For a server that is away: longer than a holiday, and not for good. */
const OLD_KEY_DAYS = 30;
const HOUR = 60 * 60_000;
const DAY = 24 * HOUR;
/** Of a server that is there and did not take the new key. Each time can be a failed sign-in there. */
const ASKED_EVERY = HOUR;
/** Keys one server has got and not let go of. */
const MOST_OLD_THERE = 50;

/** Until all of it is done, or for so long. */
const inTime = async (all: readonly Promise<unknown>[]): Promise<void> => {
  await Promise.race([Promise.all(all), Bun.sleep(KEYS_WITHIN)]);
};

/** Whether it may be asked to do something: one that is away does it when it is back. */
const isThere = (host: BoxHost): boolean => !['offline', 'refused'].includes(host.box().state);

const shownKey = ({ publicKey, fingerprint, source }: SshKey): SshKey => ({
  publicKey,
  fingerprint,
  source,
});

export class Member {
  readonly pages: Pages;
  /** Bytes from all their pages. Reading one costs the relay's only thread many times its length. */
  readonly sent: Budget;
  readonly providers: ProviderDesk;
  private readonly hosts = new Map<string, BoxHost>();
  private readonly watched = new Set<string>();
  private readonly pasts = new Map<string, History>();
  /** Without its private half; still known when an operator deleted the rows. */
  private key: SshKey;
  /** By box, what the relay made before that and the server may have still: known as long. */
  private readonly before = new Map<string, Set<string>>();
  /** When a box with old keys was asked last to take the key of now. Not in here: it never was. */
  private readonly asked = new Map<string, Millis>();
  /** By box, what writes into its file of keys: one at a time, and the one that waits to hand over. */
  private readonly keys = new Map<string, { readonly turn: Turns; next: Promise<void> | null }>();
  /** How often the key was changed: the same one again is another change. */
  private changes = 0;

  get shownKey(): SshKey {
    return this.key;
  }

  /** `null` when it was taken off the list. */
  boxOf(id: string): Box | null {
    return this.hosts.get(id)?.box() ?? null;
  }

  constructor(
    public me: Me,
    readonly store: MemberStore,
    private readonly parts: MemberParts,
  ) {
    this.pages = new Pages(parts.log);
    this.sent = new Budget(SENT_AT_ONCE, SENT_A_SECOND, parts.providers.now);
    this.providers = new ProviderDesk({
      ...parts.providers,
      store,
      push: (key, push) => this.push(key, push),
      changed: () => this.each((host) => host.syncProviders()),
    });
    this.key = shownKey(store.key());
    // Whether it got the key of now the relay before this one knew: it may have.
    for (const { box } of store.waiting()) this.asked.set(box, 0);
    for (const spec of store.boxes()) this.makeHost(spec).open();
  }

  private each(act: (host: BoxHost) => void): void {
    for (const host of this.hosts.values()) act(host);
  }

  private push(key: string, push: Push): void {
    for (const page of this.pages) page.push(key, push);
  }

  /** With what only the store knows of it. */
  private shown(box: Box): Box {
    const old = this.store.oldKey(box.id);
    return old === null ? box : { ...box, oldKeyUntil: old.until };
  }

  private tellBox(box: Box): void {
    this.push(`box:${box.id}`, { t: 'box', box: this.shown(box) });
  }

  private makeHost(spec: BoxSpec): BoxHost {
    const { id } = spec;
    const env: BoxEnv = {
      spec,
      key: () => this.store.key(),
      oldKey: () => this.store.oldKey(id)?.privateKey ?? null,
      providers: () => this.store.providers(),
      defaults: () => ({ model: this.store.model() }),
      notes: this.store.notes(id),
      member: this.me.uid,
      dial: this.parts.dial,
      githubToken: () => this.githubToken(id),
    };
    const isMine = () => this.hosts.get(id) === host;
    const { log, providers } = this.parts;
    const way = wayOf(() => this.me.login, log, providers.now);
    const host: BoxHost = this.parts.ssh.host(env, {
      signedIn: () => {
        if (isMine()) void this.handOver(id, host);
      },
      box: (box) => {
        if (!isMine()) return; // a last word of one that was removed
        way(box);
        for (const page of this.pages) page.drop(`vitals:${id}`);
        this.tellBox(box);
      },
      vitals: (vitals) => {
        if (!isMine()) return;
        this.pasts.get(id)?.add(vitals);
        this.push(`vitals:${id}`, { t: 'vitals', box: id, vitals });
      },
      session: (session) => {
        if (isMine()) this.changed(host, session);
      },
      sessionGone: (session) => {
        if (isMine()) this.gone(id, session);
      },
    });
    this.hosts.set(id, host);
    this.before.set(id, new Set(this.store.madeBefore(id)));
    this.keys.set(id, { turn: turns(1), next: null });
    host.expect(this.pages.any);
    this.pasts.set(id, new History());
    return host;
  }

  private async githubToken(except: string): Promise<string | null> {
    for (const [id, host] of this.hosts) {
      if (id === except) continue;
      // A box that is offline has none to give: the next one is asked.
      const token = await host.githubToken().catch(() => null);
      if (token !== null) return token;
    }
    return null;
  }

  private changed(host: BoxHost, session: Session): void {
    this.push(`session:${session.id}`, { t: 'session', session });
    const before = this.store.state(session.id);
    if (before === session.state) return;
    this.store.setState(session.box, session.id, session.state);
    // Without a state before it, the session is new here and nobody waits for its end.
    if (before === null || !needsYou(session.state)) return;
    for (const page of this.pages) if (page.sees(session.id)) return;
    void this.tell(host, session);
  }

  private async tell(host: BoxHost, session: Session): Promise<void> {
    try {
      const token = this.store.notifyToken();
      if (token === null) return;
      const notice = noticeOf(session, host.box());
      const sent = await this.parts.notifier.send(this.me.uid, token, notice);
      // A page that connected meanwhile may have brought a fresh one.
      if (sent === 'refused' && this.store.notifyToken() === token) this.store.setNotifyToken(null);
    } catch (thrown) {
      this.parts.log('a push message failed', thrown);
    }
  }

  private gone(box: string, session: string): void {
    this.store.setState(box, session, null);
    this.push(`session:${session}`, { t: 'session.gone', session });
    for (const page of this.pages) page.forget((id) => id === session);
    this.parts.uploads.endSession(session);
  }

  connect(page: Page): void {
    this.pages.add(page);
    this.rewatch();
  }

  /** `code`: of the socket; anything but a page that was left is a connection that broke. */
  disconnect(page: Page, code?: number): void {
    if (code !== undefined && !LEFT.has(code)) {
      const lasted = span(this.parts.providers.now() - page.since);
      this.parts.log(`${this.me.login}: a page was lost after ${lasted} (${code})`);
    }
    page.end();
    this.pages.delete(page);
    this.rewatch();
  }

  snapshot(relay: Snapshot['relay']): Snapshot {
    const hosts = [...this.hosts.values()];
    return {
      me: this.me,
      relay: { ...relay, oldKeyDays: OLD_KEY_DAYS },
      boxes: hosts.map((host) => this.shown(host.box())).sort((a, b) => a.order - b.order),
      sessions: hosts.flatMap((host) => host.sessions()),
      providers: this.providers.list(),
      key: this.key,
      defaults: { model: this.store.model() },
    };
  }

  /** The member's own box, else `not_found`, as for one that does not exist. */
  host(box: string): BoxHost {
    const host = this.hosts.get(box);
    if (host === undefined) throw refuse('not_found', 'This server is not on your list.');
    return host;
  }

  history(box: string): readonly Sample[] {
    this.host(box);
    return this.pasts.get(box)?.list() ?? [];
  }

  hostOf(session: string): BoxHost {
    const host = this.hosts.get(session.split('.', 1)[0] ?? '');
    if (host === undefined) throw refuse('not_found', 'This session is gone.');
    return host;
  }

  addBox(
    input: Pick<BoxSpec, 'host' | 'port' | 'user'> & {
      readonly name?: string;
      readonly password?: string;
    },
  ): Box {
    const { host, port, user, password } = input;
    const boxes = this.store.boxes();
    if (boxes.some((box) => box.host === host && box.port === port && box.user === user)) {
      throw refuse('exists', `${user}@${host} is on your list already.`);
    }
    if (boxes.length >= MOST_BOXES) {
      throw refuse('too_many', `A member has at most ${MOST_BOXES} servers on a relay.`);
    }
    const spec: BoxSpec = {
      id: crypto.randomUUID().replaceAll('-', '').slice(0, 12),
      name: input.name ?? host,
      host,
      port,
      user,
      order: boxes.length,
      limit: DEFAULT_LIMIT,
    };
    this.store.addBox(spec);
    const made = this.makeHost(spec);
    made.open(password === undefined ? undefined : { password });
    const box = made.box();
    this.push(`box:${spec.id}`, { t: 'box', box });
    return box;
  }

  editBox(
    id: string,
    change: { readonly name?: string; readonly limit?: number; readonly order?: number },
  ): Box {
    const host = this.host(id);
    const before = this.store.boxes();
    const old = before.find((box) => box.id === id);
    if (old === undefined) throw refuse('not_found', 'This server is not on your list.');
    const edited = { ...old, name: change.name ?? old.name, limit: change.limit ?? old.limit };
    const others = before.filter((box) => box.id !== id);
    const place = Math.min(change.order ?? before.indexOf(old), others.length);
    const after = [...others.slice(0, place), edited, ...others.slice(place)].map((box, order) => ({
      ...box,
      order,
    }));
    const moved = after.filter((box) => box.id === id || before[box.order]?.id !== box.id);
    this.store.saveBoxes(moved);
    for (const spec of moved) {
      const its = this.host(spec.id);
      its.edit(spec);
      this.tellBox(its.box());
    }
    return this.shown(host.box());
  }

  async removeBox(id: string): Promise<void> {
    const host = this.host(id);
    this.hosts.delete(id);
    this.before.delete(id);
    this.keys.delete(id);
    this.pasts.delete(id);
    this.watched.delete(id);
    for (const { id: session } of host.sessions()) this.gone(id, session);
    for (const page of this.pages) {
      page.forget((session) => session.startsWith(`${id}.`));
      page.drop(`vitals:${id}`);
    }
    this.store.removeBox(id);
    this.push(`box:${id}`, { t: 'box.gone', box: id });
    await host.close();
  }

  /** A box is watched while any page watches it, and ready for one while any is open. */
  rewatch(): void {
    for (const [id, host] of this.hosts) {
      host.expect(this.pages.any);
      const on = [...this.pages].some((page) => page.watching.has(id));
      if (on === this.watched.has(id)) continue;
      if (on) this.watched.add(id);
      else this.watched.delete(id);
      host.watch(on);
    }
  }

  /**
   * Another key from now on. A box that answers takes it at once, any other when it is back: until
   * then the store keeps the old one for it.
   */
  async changeKey(key: KeyPair): Promise<void> {
    const strangers = new Set<string>();
    const without = new Set<string>();
    for (const [id, host] of this.hosts) {
      const { state, why, name } = host.box();
      // One that is not who it was did not get as far as the key.
      if (state === 'refused' && why?.code !== 'host_key_changed') strangers.add(id);
      if (!this.asked.has(id)) without.add(id);
      else if ((this.before.get(id)?.size ?? 0) >= MOST_OLD_THERE) {
        throw refuse(
          'too_many',
          `${name} has not taken your last ${MOST_OLD_THERE} keys.`,
          'Look for PubkeyAuthentication and AuthorizedKeysFile in its sshd settings, or take it off your list.',
        );
      }
    }
    this.store.replaceKey(key, this.keptUntil(), strangers, without);
    this.key = shownKey(key);
    this.changes += 1;
    this.asked.clear();
    for (const id of this.hosts.keys()) this.before.set(id, new Set(this.store.madeBefore(id)));
    await inTime([...this.hosts].map(([id, host]) => this.handOver(id, host)));
    this.tellBoxes();
    // One that did not take the old key may take this one; by itself it does not ask again.
    this.each((host) => {
      if (host.box().state === 'refused') host.open();
    });
  }

  private keptUntil(): Millis {
    return this.parts.providers.now() + OLD_KEY_DAYS * DAY;
  }

  /**
   * The key of now goes to a box that may not have it, and those before it leave: one of them may
   * have been replaced because somebody else has it. Cut off anywhere, the next connection does it,
   * and `sweep` while this one lasts: that is `again`.
   */
  private async handOver(id: string, host: BoxHost, again = false): Promise<void> {
    const keys = this.keys.get(id);
    // One that waits already has yet to begin, so it does for all: no row grows behind a box that hangs.
    if (keys === undefined || !isThere(host)) return;
    if (keys.next !== null) return keys.next;
    let waits = true;
    const turn = keys.turn(() => {
      waits = false;
      keys.next = null;
      return this.give(id, host, again);
    });
    if (waits) keys.next = turn;
    return turn;
  }

  private async give(id: string, host: BoxHost, again: boolean): Promise<void> {
    const { changes } = this;
    /** Not when the box was removed meanwhile, or yet another key came: that has the next turn. */
    const holds = () => this.hosts.get(id) === host && this.changes === changes;
    if (!holds() || !isThere(host)) return;
    try {
      if (this.store.oldKeys(id).length === 0) return;
      this.asked.set(id, this.parts.providers.now());
      // It is there, and until this is done the old key may be the only one it takes.
      this.store.keepOldKey(id, this.keptUntil());
      await host.trust(this.store.key());
      if (!holds()) return;
      await host.prove();
      if (!holds()) return;
      this.store.dropOldKeys(id);
      this.tellBox(host.box());
      for (const publicKey of this.store.oldKeys(id)) {
        await host.distrust(publicKey, { leaving: false });
        if (!holds()) return;
        this.store.takenOff(id, publicKey);
        this.before.get(id)?.delete(publicKey);
      }
    } catch (thrown) {
      if (!holds()) return;
      this.tellBox(host.box());
      const why = problemIn(thrown);
      // That is in the log already.
      if (why?.code === 'offline' || (again && why !== null)) return;
      this.parts.log('a box did not take a key', thrown);
    }
  }

  private tellBoxes(): void {
    this.each((host) => this.tellBox(host.box()));
  }

  /** The old key goes now, whoever still waits for it: its member says so. */
  forgetOldKeys(): void {
    if (!this.store.dropOldKeys(null)) return;
    this.each((host) => host.forgetOldKey());
    this.tellBoxes();
  }

  /**
   * What was kept long enough for a server that is away goes. One that is there is asked again to
   * take the key of now: while it does not, the one before is its only way in, and stays.
   */
  sweep(): void {
    const now = this.parts.providers.now();
    for (const { box, until } of this.store.waiting()) {
      const host = this.hosts.get(box);
      const state = host?.box().state;
      if (host === undefined || state === 'connecting') continue;
      if (state === 'online' || state === 'setup') {
        if (now - (this.asked.get(box) ?? 0) >= ASKED_EVERY) void this.handOver(box, host, true);
      } else if (until !== null && until <= now) {
        this.store.dropOldKeys(box);
        host.forgetOldKey();
        this.tellBox(host.box());
      }
    }
  }

  /** For good: the keys that are deleted here are taken off each box that is signed in. */
  async leave(code: number, why: string): Promise<void> {
    this.pages.close(code, why);
    const { publicKey, source } = this.key;
    const hosts = [...this.hosts];
    this.hosts.clear(); // nothing is handed over from here on
    // After what is under way there: that may bring a key.
    const inTurn = async (id: string, act: () => Promise<void>) => this.keys.get(id)?.turn(act);
    await inTime(
      hosts.map(([id, host]) =>
        inTurn(id, async () => {
          // Only keys the relay made: the member's own may have been there before, as their only way in.
          const made = [...(this.before.get(id) ?? []), ...(source === 'made' ? [publicKey] : [])];
          for (const each of made) {
            await host.distrust(each, { leaving: true }).catch((thrown) => {
              // One that is away keeps it: nobody can help that.
              if (problemIn(thrown)?.code === 'offline') return;
              this.parts.log('a box kept an old key', thrown);
            });
          }
        }),
      ),
    );
    await Promise.allSettled(hosts.map(([, host]) => host.close()));
    await this.close(code, why);
  }

  /** `why` tells the pages; the boxes and what runs on them stay as they are. */
  async close(code: number, why: string): Promise<void> {
    this.pages.close(code, why);
    this.providers.close();
    this.parts.uploads.endMember(this.me.uid);
    const hosts = [...this.hosts.values()];
    this.hosts.clear();
    await Promise.allSettled(hosts.map((host) => host.close()));
  }
}
