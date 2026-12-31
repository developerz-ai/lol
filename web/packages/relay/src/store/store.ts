// relay.db: who is a member, and through `MemberStore` what is theirs.
import { Database } from 'bun:sqlite';
import { existsSync, renameSync, rmSync } from 'node:fs';
import type { Me, Millis } from '@web/protocol';
import type { KeyPair } from '../box/port';
import { type Seal, sealWith } from '../secret';
import { MemberStore } from './member-store';
import { migrate } from './schema';

const PROBE = 'seal';
/** The time somebody joined who has not. */
export const NOT_YET = 0;

export interface Listed {
  readonly login: string;
  readonly uid: string;
  readonly joinedAt: Millis;
  readonly boxes: number;
}

export class Store {
  private readonly seal: Seal;
  private version = 0;

  constructor(
    private readonly db: Database,
    secret: string,
  ) {
    this.seal = sealWith(secret);
    this.probeSeal();
    this.changedElsewhere();
  }

  static open(path: string, secret: string): Store {
    const db = new Database(path, { create: true, strict: true });
    db.run('PRAGMA journal_mode = WAL');
    db.run('PRAGMA synchronous = NORMAL');
    db.run('PRAGMA foreign_keys = ON');
    db.run('PRAGMA busy_timeout = 5000');
    migrate(db);
    return new Store(db, secret);
  }

  /** Another secret is found at the start, not at the first key somebody needs. */
  private probeSeal(): void {
    const row = this.db
      .query<{ value: Uint8Array }, [string]>('SELECT value FROM meta WHERE name = ?')
      .get(PROBE);
    if (row === null) {
      this.db
        .query('INSERT INTO meta (name, value) VALUES (?, ?)')
        .run(PROBE, this.seal.seal(PROBE, PROBE));
    } else {
      this.seal.open(PROBE, row.value);
    }
  }

  /** Made once: how a page tells this relay from another, also when its address changes. */
  id(): string {
    const made = crypto.randomUUID();
    this.db
      .query('INSERT INTO meta (name, value) VALUES (?, ?) ON CONFLICT DO NOTHING')
      .run('id', new TextEncoder().encode(made));
    const row = this.db
      .query<{ value: Uint8Array }, []>("SELECT value FROM meta WHERE name = 'id'")
      .get();
    return row === null ? made : new TextDecoder().decode(row.value);
  }

  members(): readonly Me[] {
    return this.db
      .query<Me, []>('SELECT uid, login, name, avatar FROM members ORDER BY joined_at, uid')
      .all();
  }

  /** For whoever runs the relay. */
  listed(): readonly Listed[] {
    return this.db
      .query<Listed, []>(
        `SELECT login, uid, joined_at AS joinedAt,
           (SELECT count(*) FROM boxes WHERE member = uid) AS boxes
         FROM members ORDER BY joined_at, uid`,
      )
      .all();
  }

  /** Set up by whoever runs the relay, and not here yet: they join with the password as all do. */
  invite(me: Me, key: KeyPair): void {
    this.join(me, key, NOT_YET);
  }

  invited(): readonly string[] {
    return this.listed()
      .filter(({ joinedAt }) => joinedAt === NOT_YET)
      .map(({ uid }) => uid);
  }

  arrived(uid: string, now: Millis): void {
    this.db.query('UPDATE members SET joined_at = ? WHERE uid = ?').run(now, uid);
  }

  has(uid: string): boolean {
    return this.db.query('SELECT 1 FROM members WHERE uid = ?').get(uid) !== null;
  }

  join(me: Me, key: KeyPair, now: Millis): void {
    this.db.transaction(() => {
      this.db
        .query('INSERT INTO members (uid, login, name, avatar, joined_at) VALUES (?, ?, ?, ?, ?)')
        .run(me.uid, me.login, me.name, me.avatar, now);
      this.of(me.uid).setKey(key);
    })();
  }

  /** A login or a picture changed on GitHub. */
  rename(me: Me): void {
    this.db
      .query('UPDATE members SET login = ?, name = ?, avatar = ? WHERE uid = ?')
      .run(me.login, me.name, me.avatar, me.uid);
  }

  /** Everything of a member goes with the row. */
  leave(uid: string): void {
    this.db.query('DELETE FROM members WHERE uid = ?').run(uid);
  }

  of(uid: string): MemberStore {
    return new MemberStore(this.db, this.seal, uid);
  }

  /** Whether another program wrote to the file since this was asked last: an operator's command. */
  changedElsewhere(): boolean {
    const row = this.db.query<{ data_version: number }, []>('PRAGMA data_version').get();
    const before = this.version;
    this.version = row?.data_version ?? 0;
    return before !== this.version;
  }

  /** Throws when the file cannot be read any more. */
  check(): void {
    this.db.query('SELECT 1 FROM meta LIMIT 1').get();
  }

  close(): void {
    this.db.run('PRAGMA wal_checkpoint(TRUNCATE)');
    this.db.close();
  }
}

/** A whole copy of a database in use. */
export const backup = (from: string, to: string): void => {
  const db = new Database(from, { readonly: true, strict: true });
  try {
    db.query('VACUUM INTO ?').run(to);
  } finally {
    db.close();
  }
};

const beforeOf = (path: string): string => `${path}.before`;

/** Before an update: the data as the relay of now can read it. */
export const keep = (path: string): void => {
  forgetKept(path);
  backup(path, beforeOf(path));
};

/** The update works, so nobody goes back any more; and what a member has who leaves is in no copy. */
export const forgetKept = (path: string): void => rmSync(beforeOf(path), { force: true });

/** How far its tables are; `null` when it cannot be read. */
const stepOf = (path: string): number | null => {
  try {
    using db = new Database(path, { readonly: true, strict: true });
    return (
      db.query<{ user_version: number }, []>('PRAGMA user_version').get()?.user_version ?? null
    );
  } catch {
    return null; // not there, or broken: the copy is what counts then
  }
};

/**
 * After an update that did not work, while no relay runs. The copy only counts where the relay from
 * before cannot read what is there now: else what was written since stays. Whether it was needed.
 */
export const goBack = (path: string): boolean => {
  const copy = beforeOf(path);
  if (!existsSync(copy)) return false;
  if (stepOf(path) === stepOf(copy)) {
    forgetKept(path);
    return false;
  }
  // What was written and not yet put into the file is of the new one: over the copy it would break it.
  for (const rest of ['-wal', '-shm']) rmSync(path + rest, { force: true });
  renameSync(copy, path);
  return true;
};
