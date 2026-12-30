// The key that signs in at a member's servers: a new one goes there, the ones before it leave, and
// all of them do when the member goes. Hosts come and go in `hosts`, which is the member's.
import type { Box, KeptKeys, Millis, SshKey } from '@web/protocol';
import type { BoxHost, KeyPair } from './box/port';
import { problemIn, refuse } from './problem';
import type { MemberStore } from './store/member-store';
import { type Turns, turns } from './turns';

export interface KeyringParts {
  readonly store: MemberStore;
  readonly hosts: ReadonlyMap<string, BoxHost>;
  readonly now: () => Millis;
  readonly log: (line: string, thrown?: unknown) => void;
  /** Something of this box is new that only the store knows. */
  readonly tell: (box: Box) => void;
}

/** A box that hangs does not hold up a new key, or a goodbye. */
const KEYS_WITHIN = 5_000;
/** For a server that is away: longer than a holiday, and not for good. */
export const OLD_KEY_DAYS = 30;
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

export class Keyring {
  /** Without its private half; still known when an operator deleted the rows. */
  private key: SshKey;
  /** By box, what the relay made before that and the server may have still: known as long. */
  private readonly before = new Map<string, Set<string>>();
  /** When a box with old keys was asked last to take the key of now. Not in here: it never was. */
  private readonly asked = new Map<string, Millis>();
  /** By box, what writes into its file of keys: one at a time, and the one that waits to hand over. */
  private readonly rows = new Map<string, { readonly turn: Turns; next: Promise<void> | null }>();
  /** How often the key was changed: the same one again is another change. */
  private changes = 0;

  constructor(private readonly parts: KeyringParts) {
    this.key = shownKey(parts.store.key());
    // Whether it got the key of now the relay before this one knew: it may have.
    for (const { box } of parts.store.waiting()) this.asked.set(box, 0);
  }

  get shown(): SshKey {
    return this.key;
  }

  add(id: string): void {
    this.before.set(id, new Set(this.parts.store.madeBefore(id)));
    this.rows.set(id, { turn: turns(1), next: null });
  }

  remove(id: string): void {
    this.before.delete(id);
    this.rows.delete(id);
  }

  /**
   * Another key from now on. A box that answers takes it at once, any other when it is back: until
   * then the store keeps the old one for it.
   */
  async change(key: KeyPair): Promise<void> {
    const { store, hosts } = this.parts;
    const strangers = new Set<string>();
    const without = new Set<string>();
    for (const [id, host] of hosts) {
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
    store.replaceKey(key, this.keptUntil(), strangers, without);
    this.key = shownKey(key);
    this.changes += 1;
    this.asked.clear();
    for (const id of hosts.keys()) this.before.set(id, new Set(store.madeBefore(id)));
    await inTime([...hosts].map(([id, host]) => this.handOver(id, host)));
    this.tellAll();
    // One that did not take the old key may take this one; by itself it does not ask again.
    for (const host of hosts.values()) if (host.box().state === 'refused') host.open();
  }

  private keptUntil(): Millis {
    return this.parts.now() + OLD_KEY_DAYS * DAY;
  }

  /**
   * The key of now goes to a box that may not have it, and those before it leave: one of them may
   * have been replaced because somebody else has it. Cut off anywhere, the next connection does it,
   * and `sweep` while this one lasts: that is `again`.
   */
  async handOver(id: string, host: BoxHost, again = false): Promise<void> {
    const row = this.rows.get(id);
    // One that waits already has yet to begin, so it does for all: no row grows behind a box that hangs.
    if (row === undefined || !isThere(host)) return;
    if (row.next !== null) return row.next;
    let waits = true;
    const turn = row.turn(() => {
      waits = false;
      row.next = null;
      return this.give(id, host, again);
    });
    if (waits) row.next = turn;
    return turn;
  }

  private async give(id: string, host: BoxHost, again: boolean): Promise<void> {
    const { changes } = this;
    const { store, hosts, now, log, tell } = this.parts;
    /** Not when the box was removed meanwhile, or yet another key came: that has the next turn. */
    const holds = () => hosts.get(id) === host && this.changes === changes;
    if (!holds() || !isThere(host)) return;
    try {
      if (store.oldKeys(id).length === 0) return;
      this.asked.set(id, now());
      // It is there, and until this is done the old key may be the only one it takes.
      store.keepOldKey(id, this.keptUntil());
      await host.trust(store.key());
      if (!holds()) return;
      await host.prove();
      if (!holds()) return;
      store.dropOldKeys(id);
      tell(host.box());
      for (const publicKey of store.oldKeys(id)) {
        await host.distrust(publicKey, { leaving: false });
        if (!holds()) return;
        store.takenOff(id, publicKey);
        this.before.get(id)?.delete(publicKey);
      }
    } catch (thrown) {
      if (!holds()) return;
      tell(host.box());
      const why = problemIn(thrown);
      // That is in the log already.
      if (why?.code === 'offline' || (again && why !== null)) return;
      log('a box did not take a key', thrown);
    }
  }

  private tellAll(): void {
    for (const host of this.parts.hosts.values()) this.parts.tell(host.box());
  }

  /** The old key goes now, whoever still waits for it: its member says so. */
  forget(): void {
    if (!this.parts.store.dropOldKeys(null)) return;
    for (const host of this.parts.hosts.values()) host.forgetOldKey();
    this.tellAll();
  }

  /**
   * What was kept long enough for a server that is away goes. One that is there is asked again to
   * take the key of now: while it does not, the one before is its only way in, and stays.
   */
  sweep(): void {
    const { store, hosts, now, tell } = this.parts;
    for (const { box, until } of store.waiting()) {
      const host = hosts.get(box);
      const state = host?.box().state;
      if (host === undefined || state === 'connecting') continue;
      if (state === 'online' || state === 'setup') {
        if (now() - (this.asked.get(box) ?? 0) >= ASKED_EVERY) void this.handOver(box, host, true);
      } else if (until !== null && until <= now()) {
        store.dropOldKeys(box);
        host.forgetOldKey();
        tell(host.box());
      }
    }
  }

  /**
   * The member goes: every key the relay made is taken off these. They are no member's any more, so
   * nothing is handed over there. Returns those that may have a key still. One that has none goes
   * from `from` and is closed at once: it would go on to sign in while the others take their time.
   */
  async takeOff(from: Map<string, BoxHost>): Promise<readonly KeptKeys[]> {
    const { publicKey, source } = this.key;
    const all = [...from].map(([id, host]) => {
      // Not the member's own: it may have been there before, as their only way in.
      const made = [...(this.before.get(id) ?? []), ...(source === 'made' ? [publicKey] : [])];
      if (made.length === 0) from.delete(id);
      return { host, keys: new Set(made) };
    });
    await inTime(
      all.map(async ({ host, keys }) => {
        if (keys.size === 0) await host.close();
        for (const each of keys) {
          try {
            await host.distrust(each, { leaving: true });
            keys.delete(each);
          } catch (thrown) {
            if (problemIn(thrown)?.code !== 'offline') this.parts.log('a box kept a key', thrown);
          }
        }
      }),
    );
    return all
      .filter(({ keys }) => keys.size > 0)
      .map(({ host: its, keys }) => {
        const { name, host, port, user } = its.box();
        return { name, host, port, user, keys: [...keys] };
      });
  }
}
