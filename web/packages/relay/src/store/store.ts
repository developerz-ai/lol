// relay.db: who is a member, and through `MemberStore` what is theirs.
import { Database, SQLiteError } from 'bun:sqlite';
import {
  lstatSync,
  mkdtempSync,
  readdirSync,
  realpathSync,
  renameSync,
  rmSync,
  statSync,
} from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { defineError } from '@ultimat3/core/page';
import type { Me, Millis } from '@web/protocol';
import type { KeyPair } from '../box/port';
import { type Seal, sealWith } from '../secret';
import { MemberStore } from './member-store';
import { migrate } from './schema';

const NoCopy = defineError<{ readonly path: string }>({
  code: 'X_LOL_RELAY_COPY',
  title: 'the copy would write over something else',
  offSocket: true,
  cause: (p) => `${p.path} is there, and is no copy of this relay's data`,
  fix: 'relay backup /data/copy.db   # a new name, or that of a copy made before',
});

const PROBE = 'seal';
/** The time somebody joined who has not. */
export const NOT_YET = 0;

export interface Listed {
  readonly login: string;
  readonly uid: string;
  readonly joinedAt: Millis;
  readonly boxes: number;
}

const BUSY_MS = 5000;

/** A file becomes a WAL one once. SQLite does not wait for others who do that, whatever its timeout. */
const beginWal = (db: Database): void => {
  const end = performance.now() + BUSY_MS;
  for (;;) {
    try {
      db.run('PRAGMA journal_mode = WAL');
      return;
    } catch (error) {
      const isBusy = error instanceof SQLiteError && error.code?.startsWith('SQLITE_BUSY') === true;
      if (!isBusy || performance.now() > end) throw error;
      Bun.sleepSync(10);
    }
  }
};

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
    // Before all that another program may hold: a command can start at the same moment as the relay.
    db.run(`PRAGMA busy_timeout = ${BUSY_MS}`);
    beginWal(db);
    db.run('PRAGMA synchronous = NORMAL');
    db.run('PRAGMA foreign_keys = ON');
    // What is deleted is written over in the file, not only left out of the tables.
    db.run('PRAGMA secure_delete = ON');
    migrate(db);
    return new Store(db, secret);
  }

  /** Another secret is found at the start, not at the first key somebody needs. */
  private probeSeal(): void {
    this.db
      .query('INSERT INTO meta (name, value) VALUES (?, ?) ON CONFLICT DO NOTHING')
      .run(PROBE, this.seal.seal(PROBE, PROBE));
    const row = this.db
      .query<{ value: Uint8Array }, [string]>('SELECT value FROM meta WHERE name = ?')
      .get(PROBE);
    if (row !== null) this.seal.open(PROBE, row.value);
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
    // They stand in the file beside as well, until that begins anew.
    this.db.run('PRAGMA wal_checkpoint(TRUNCATE)');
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

/** What `ask` answers of a database; `null` when it cannot be read. */
const ofFile = <T>(path: string, ask: (db: Database) => T | null): T | null => {
  try {
    using db = new Database(path, { readonly: true, strict: true });
    return ask(db);
  } catch {
    return null; // not there, broken, or another program's
  }
};

/** How far its tables are. */
const stepOf = (path: string): number | null =>
  ofFile(
    path,
    (db) =>
      db.query<{ n: number }, []>('SELECT user_version AS n FROM pragma_user_version').get()?.n ??
      null,
  );

/** Whose data it is: the probe is sealed once, with a salt of its own, when a relay's data begins. */
const relayOf = (path: string): string | null =>
  ofFile(
    path,
    (db) =>
      db
        .query<{ seal: string }, [string]>('SELECT hex(value) AS seal FROM meta WHERE name = ?')
        .get(PROBE)?.seal ?? null,
  );

/** Also a link that leads nowhere. */
const isThere = (path: string): boolean => lstatSync(path, { throwIfNoEntry: false }) !== undefined;

/** What SQLite keeps beside a database in use. */
const besides = (path: string): readonly string[] => [`${path}-wal`, `${path}-shm`];

/**
 * A database takes the name of another. What that one has written and not yet put into its file
 * goes with it: over the new one it would break it.
 */
const takePlace = (from: string, of: string): void => {
  for (const rest of besides(of)) rmSync(rest, { force: true });
  renameSync(from, of);
};

const beforeOf = (path: string): string => `${path}.before`;

/** A folder of its own for a copy that is not whole yet. */
const halfOf = (path: string): string => `${path}.half-`;
/** Of copies that were cut off. Only beside the relay's own data: elsewhere such a name is anybody's. */
const forgetHalves = (path: string): void => {
  const half = basename(halfOf(path));
  for (const name of readdirSync(dirname(path))) {
    // As `mkdtemp` ends them, with nothing in it but such a copy.
    if (!name.startsWith(half) || name.length !== half.length + 6) continue;
    const at = join(dirname(path), name);
    const isOurs =
      statSync(at).isDirectory() &&
      readdirSync(at).every((one) => /^copy\.db(-journal|-wal|-shm)?$/.test(one));
    if (isOurs) rmSync(at, { recursive: true, force: true });
  }
};

/**
 * A whole copy of a database in use. It has its name once it is whole. It takes the place of a copy
 * of the same relay's from before, as one that is made every day has to, and of nothing else.
 */
export const backup = (from: string, to: string): void => {
  const isCopy = (): boolean => {
    const relay = relayOf(to);
    return relay !== null && relay === relayOf(from) && realpathSync(to) !== realpathSync(from);
  };
  // What stands beside a copy is the copy's; without one it is somebody else's.
  const others = isThere(to) ? [to].filter(() => !isCopy()) : besides(to).filter(isThere);
  if (others[0] !== undefined) throw new NoCopy({ path: others[0] });
  const half = mkdtempSync(halfOf(to));
  try {
    const whole = join(half, 'copy.db');
    using db = new Database(from, { readonly: true, strict: true });
    db.query('VACUUM INTO ?').run(whole);
    takePlace(whole, to);
  } finally {
    rmSync(half, { recursive: true, force: true });
  }
};

/** Before an update: the data as the relay of now can read it. */
export const keep = (path: string): void => {
  forgetKept(path);
  backup(path, beforeOf(path));
};

/** Which copy is there, by what the next one has otherwise; `null`: none. */
export const keptOf = (path: string): string | null => {
  const found = statSync(beforeOf(path), { throwIfNoEntry: false });
  return found === undefined ? null : `${found.ino} ${found.mtimeMs}`;
};

/**
 * The update works, so nobody goes back any more; and what a member has who leaves is in no copy. With
 * `which` only when it is that one: another update may have made its own since.
 */
export const forgetKept = (path: string, which: string | null = keptOf(path)): void => {
  if (keptOf(path) !== which) return;
  const copy = beforeOf(path);
  rmSync(copy, { force: true });
  forgetHalves(copy);
};

/**
 * After an update that did not work, while no relay runs. The copy only counts where the relay from
 * before cannot read what is there now: else what was written since stays. Whether it was needed.
 */
export const goBack = (path: string): boolean => {
  const copy = beforeOf(path);
  const kept = stepOf(copy);
  // One that cannot be read brings nobody back, and what is there now may be whole.
  if (kept === null || kept === stepOf(path)) {
    forgetKept(path);
    return false;
  }
  takePlace(copy, path);
  return true;
};
