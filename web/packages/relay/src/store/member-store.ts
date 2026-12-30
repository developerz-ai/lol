// The rows of one member. Each statement names the member, so an id of somebody else finds nothing.
import type { Database, SQLQueryBindings } from 'bun:sqlite';
import type { Millis, SessionState, Sort } from '@web/protocol';
import type { BoxSpec, KeyPair, Notes, ProviderSecret } from '../box/port';
import { refuse } from '../problem';
import type { Seal } from '../secret';

export interface StoredProvider extends ProviderSecret {
  readonly models: number | null;
  readonly addedAt: Millis;
}

interface ProviderRow {
  readonly name: string;
  readonly url: string;
  readonly key: Uint8Array | null;
  readonly sort: Sort | null;
  readonly models: number | null;
  readonly addedAt: Millis;
}

const BOX = 'id, name, host, port, user, place AS "order", most AS "limit"';
const MINE = 'box IN (SELECT id FROM boxes WHERE member = ?)';
/** Old keys noted of one box, besides those that went there. */
const MOST_OLD_KEYS = 5;

export class MemberStore {
  private left = false;

  constructor(
    private readonly file: Database,
    private readonly seal: Seal,
    private readonly uid: string,
  ) {}

  /** The way to every row but a box's notes. */
  private get db(): Database {
    if (this.left) throw refuse('not_member', 'You have left this relay.');
    return this.file;
  }

  /**
   * The member has left. Rows go by who they are, so whoever joins again has theirs in the same
   * place: what still runs for the one who left, or comes from a page of then, is refused them.
   */
  end(): void {
    this.left = true;
  }

  private run(sql: string, ...values: SQLQueryBindings[]): number {
    return this.db.query(sql).run(...values).changes;
  }

  boxes(): readonly BoxSpec[] {
    return this.db
      .query<BoxSpec, [string]>(`SELECT ${BOX} FROM boxes WHERE member = ? ORDER BY place, id`)
      .all(this.uid);
  }

  addBox(box: BoxSpec): void {
    this.run(
      'INSERT INTO boxes (id, member, name, host, port, user, place, most) VALUES (?, ?, ?, ?, ?, ?, ?, ?)',
      box.id,
      this.uid,
      box.name,
      box.host,
      box.port,
      box.user,
      box.order,
      box.limit,
    );
  }

  saveBoxes(boxes: readonly BoxSpec[]): void {
    this.db.transaction(() => {
      for (const box of boxes) {
        this.run(
          'UPDATE boxes SET name = ?, place = ?, most = ? WHERE id = ? AND member = ?',
          box.name,
          box.order,
          box.limit,
          box.id,
          this.uid,
        );
      }
    })();
  }

  removeBox(id: string): void {
    this.run('DELETE FROM boxes WHERE id = ? AND member = ?', id, this.uid);
  }

  /**
   * Of one box, whose id is never another's: without its row there is nothing to read, and nothing
   * is written. So this refuses nothing: a host that is about to end may note something still.
   */
  notes(box: string): Notes {
    const { file: db, uid } = this;
    const run = (sql: string, ...values: SQLQueryBindings[]) => db.query(sql).run(...values);
    return {
      get: (name) =>
        db
          .query<{ value: string }, [string, string, string]>(
            `SELECT value FROM notes WHERE box = ? AND name = ? AND ${MINE}`,
          )
          .get(box, name, uid)?.value ?? null,
      set: (name, value) => {
        if (value === null) {
          run(`DELETE FROM notes WHERE box = ? AND name = ? AND ${MINE}`, box, name, uid);
          return;
        }
        // From the member's own box or not at all: a note that comes after the box is gone has no row.
        run(
          `INSERT INTO notes (box, name, value) SELECT id, ?, ? FROM boxes WHERE id = ? AND member = ?
           ON CONFLICT (box, name) DO UPDATE SET value = excluded.value`,
          name,
          value,
          box,
          uid,
        );
      },
      names: (prefix) =>
        db
          .query<{ name: string }, [string, string, string, string]>(
            `SELECT name FROM notes WHERE box = ? AND substr(name, 1, length(?)) = ? AND ${MINE} ORDER BY name`,
          )
          .all(box, prefix, prefix, uid)
          .map((row) => row.name),
    };
  }

  /** The state a session had when the relay last heard of it. */
  state(session: string): SessionState | null {
    return (
      this.db
        .query<{ state: SessionState }, [string, string]>(
          `SELECT state FROM states WHERE session = ? AND ${MINE}`,
        )
        .get(session, this.uid)?.state ?? null
    );
  }

  setState(box: string, session: string, state: SessionState | null): void {
    if (state === null) {
      this.run(`DELETE FROM states WHERE session = ? AND ${MINE}`, session, this.uid);
      return;
    }
    this.run(
      `INSERT INTO states (session, box, state) SELECT ?, id, ? FROM boxes WHERE id = ? AND member = ?
       ON CONFLICT (session) DO UPDATE SET state = excluded.state`,
      session,
      state,
      box,
      this.uid,
    );
  }

  key(): KeyPair {
    const row = this.db
      .query<Omit<KeyPair, 'privateKey'> & { readonly private: Uint8Array }, [string]>(
        'SELECT public AS publicKey, fingerprint, source, private FROM keys WHERE member = ?',
      )
      .get(this.uid);
    if (row === null) return { publicKey: '', fingerprint: '', source: 'made', privateKey: '' };
    const { private: sealed, ...open } = row;
    return { ...open, privateKey: this.seal.open(`key:${this.uid}`, sealed) };
  }

  setKey(key: KeyPair): void {
    this.run(
      `INSERT INTO keys (member, public, fingerprint, source, private) VALUES (?, ?, ?, ?, ?)
       ON CONFLICT (member) DO UPDATE SET public = excluded.public,
         fingerprint = excluded.fingerprint, source = excluded.source, private = excluded.private`,
      this.uid,
      key.publicKey,
      key.fingerprint,
      key.source,
      this.seal.seal(`key:${this.uid}`, key.privateKey),
    );
  }

  /**
   * Another key from now on. The one it replaces is kept for each box: whole until `until`, to sign
   * in there once more, else only as a line to take off. Not whole where an older one is, which is
   * the one that server has, and not for `strangers`, who let nobody in with it. It never went to
   * those in `without`: a few such lines are enough.
   */
  replaceKey(
    key: KeyPair,
    until: Millis,
    strangers: ReadonlySet<string>,
    without: ReadonlySet<string> = new Set(),
  ): void {
    const replace = this.db.transaction(() => {
      const old = this.key();
      this.setKey(key);
      if (old.publicKey === key.publicKey) return;
      for (const { id } of this.boxes()) {
        // Before the next line: when it is this very key that comes back, the server has that one.
        const whole = !strangers.has(id) && this.oldKey(id) === null;
        this.takenOff(id, key.publicKey);
        // One the member brought is taken off nowhere.
        if (!whole && old.source === 'brought') continue;
        if (!whole && without.has(id) && this.oldKeys(id).length >= MOST_OLD_KEYS) continue;
        this.run(
          'INSERT INTO old_keys (box, public, source, private, until) VALUES (?, ?, ?, ?, ?)',
          id,
          old.publicKey,
          old.source,
          whole ? this.seal.seal(this.oldKeyPlace(id), old.privateKey) : null,
          until,
        );
      }
    });
    // On the disk before any server hears of it: after a power cut the relay would else be back at a
    // key that none of them takes any more.
    this.db.run('PRAGMA synchronous = FULL');
    try {
      replace();
    } finally {
      this.db.run('PRAGMA synchronous = NORMAL');
    }
  }

  private oldKeyPlace(box: string): string {
    return `old-key:${this.uid}:${box}`;
  }

  /** What signs in at this box while it may not have the key of now, and until when it is kept. */
  oldKey(box: string): { readonly privateKey: string; readonly until: Millis } | null {
    const row = this.db
      .query<{ private: Uint8Array; until: Millis }, [string, string]>(
        `SELECT private, until FROM old_keys WHERE box = ? AND private IS NOT NULL AND ${MINE}`,
      )
      .get(box, this.uid);
    if (row === null) return null;
    return { privateKey: this.seal.open(this.oldKeyPlace(box), row.private), until: row.until };
  }

  /** The public halves of all that may still be in this box's file. */
  oldKeys(box: string): readonly string[] {
    return this.db
      .query<{ public: string }, [string, string]>(
        `SELECT public FROM old_keys WHERE box = ? AND ${MINE} ORDER BY until, public`,
      )
      .all(box, this.uid)
      .map((row) => row.public);
  }

  /** Of those the ones that the relay made: the others are taken off nowhere. */
  madeBefore(box: string): readonly string[] {
    return this.db
      .query<{ public: string }, [string, string]>(
        `SELECT public FROM old_keys WHERE box = ? AND source = 'made' AND ${MINE}`,
      )
      .all(box, this.uid)
      .map((row) => row.public);
  }

  /** The boxes with old keys, and until when one of them is kept whole there. */
  waiting(): readonly { readonly box: string; readonly until: Millis | null }[] {
    return this.db
      .query<{ box: string; until: Millis | null }, [string]>(
        `SELECT box, max(CASE WHEN private IS NOT NULL THEN until END) AS until
         FROM old_keys WHERE ${MINE} GROUP BY box`,
      )
      .all(this.uid);
  }

  /** The one that signs in there stays until then. */
  keepOldKey(box: string, until: Millis): void {
    this.run(
      `UPDATE old_keys SET until = ? WHERE box = ? AND private IS NOT NULL AND ${MINE}`,
      until,
      box,
      this.uid,
    );
  }

  /**
   * Nothing but the key of now signs in at this box, `null` for all: the others are only lines to
   * take off there. Whether one was kept.
   */
  dropOldKeys(box: string | null): boolean {
    const those = `private IS NOT NULL AND (? IS NULL OR box = ?) AND ${MINE}`;
    const which = [box, box, this.uid] as const;
    return this.db.transaction(
      () =>
        this.run(`DELETE FROM old_keys WHERE source = 'brought' AND ${those}`, ...which) +
          this.run(`UPDATE old_keys SET private = NULL WHERE ${those}`, ...which) >
        0,
    )();
  }

  /** This key is not in the box's file any more, or is the member's own again. */
  takenOff(box: string, publicKey: string): void {
    this.run(
      `DELETE FROM old_keys WHERE box = ? AND public = ? AND ${MINE}`,
      box,
      publicKey,
      this.uid,
    );
  }

  private sealPlace(name: string): string {
    return `provider:${this.uid}:${name}`;
  }

  providers(): readonly StoredProvider[] {
    return this.db
      .query<ProviderRow, [string]>(
        `SELECT name, url, key, sort, models, added_at AS addedAt FROM providers
         WHERE member = ? ORDER BY added_at, name`,
      )
      .all(this.uid)
      .map((row) => ({
        ...row,
        key: row.key === null ? null : this.seal.open(this.sealPlace(row.name), row.key),
      }));
  }

  saveProvider(provider: StoredProvider): void {
    this.run(
      `INSERT INTO providers (member, name, url, key, sort, models, added_at)
       VALUES (?, ?, ?, ?, ?, ?, ?)
       ON CONFLICT (member, name) DO UPDATE SET url = excluded.url, key = excluded.key,
         sort = excluded.sort, models = excluded.models`,
      this.uid,
      provider.name,
      provider.url,
      provider.key === null ? null : this.seal.seal(this.sealPlace(provider.name), provider.key),
      provider.sort,
      provider.models,
      provider.addedAt,
    );
  }

  removeProvider(name: string): boolean {
    return this.run('DELETE FROM providers WHERE member = ? AND name = ?', this.uid, name) > 0;
  }

  model(): string | null {
    return (
      this.db
        .query<{ model: string | null }, [string]>('SELECT model FROM members WHERE uid = ?')
        .get(this.uid)?.model ?? null
    );
  }

  setModel(model: string | null): void {
    this.run('UPDATE members SET model = ? WHERE uid = ?', model, this.uid);
  }

  /** What lets the relay send this member a push message through the hub. */
  notifyToken(): string | null {
    const row = this.db
      .query<{ notify: Uint8Array | null }, [string]>('SELECT notify FROM members WHERE uid = ?')
      .get(this.uid);
    return row?.notify ? this.seal.open(`notify:${this.uid}`, row.notify) : null;
  }

  setNotifyToken(token: string | null): void {
    this.run(
      'UPDATE members SET notify = ? WHERE uid = ?',
      token === null ? null : this.seal.seal(`notify:${this.uid}`, token),
      this.uid,
    );
  }
}
