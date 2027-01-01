// The tables, as steps. A step that was released is never edited: a change is a new one.
import type { Database } from 'bun:sqlite';
import { defineError } from '@ultimat3/core/page';

const TooNew = defineError<{ readonly has: number; readonly knows: number }>({
  code: 'X_LOL_STORE_TOO_NEW',
  title: 'the stored data is of a newer relay',
  offSocket: true,
  cause: (p) => `relay.db is at step ${p.has}, this relay knows ${p.knows}`,
  fix: 'docker pull ghcr.io/developerz-ai/lol-relay:latest   # then start that image',
});

export const STEPS: readonly string[] = [
  `
  CREATE TABLE meta (name TEXT PRIMARY KEY, value BLOB NOT NULL) STRICT, WITHOUT ROWID;
  CREATE TABLE members (
    uid TEXT PRIMARY KEY,
    login TEXT NOT NULL,
    name TEXT NOT NULL,
    avatar TEXT,
    joined_at INTEGER NOT NULL,
    notify BLOB,
    model TEXT
  ) STRICT, WITHOUT ROWID;
  CREATE TABLE keys (
    member TEXT PRIMARY KEY REFERENCES members ON DELETE CASCADE,
    public TEXT NOT NULL,
    fingerprint TEXT NOT NULL,
    source TEXT NOT NULL,
    private BLOB NOT NULL
  ) STRICT, WITHOUT ROWID;
  CREATE TABLE boxes (
    id TEXT PRIMARY KEY,
    member TEXT NOT NULL REFERENCES members ON DELETE CASCADE,
    name TEXT NOT NULL,
    host TEXT NOT NULL,
    port INTEGER NOT NULL,
    user TEXT NOT NULL,
    place INTEGER NOT NULL,
    most INTEGER NOT NULL,
    UNIQUE (member, host, port, user)
  ) STRICT, WITHOUT ROWID;
  CREATE TABLE providers (
    member TEXT NOT NULL REFERENCES members ON DELETE CASCADE,
    name TEXT NOT NULL,
    url TEXT NOT NULL,
    key BLOB,
    sort TEXT,
    models INTEGER,
    added_at INTEGER NOT NULL,
    PRIMARY KEY (member, name)
  ) STRICT, WITHOUT ROWID;
  CREATE TABLE notes (
    box TEXT NOT NULL REFERENCES boxes ON DELETE CASCADE,
    name TEXT NOT NULL,
    value TEXT NOT NULL,
    PRIMARY KEY (box, name)
  ) STRICT, WITHOUT ROWID;
  CREATE TABLE states (
    session TEXT PRIMARY KEY,
    box TEXT NOT NULL REFERENCES boxes ON DELETE CASCADE,
    state TEXT NOT NULL
  ) STRICT, WITHOUT ROWID;
  `,
  // The keys before the member's own of now, for a server that may still have them in its file:
  // `private` while the new one has not signed in there, until `until` at most.
  `
  CREATE TABLE old_keys (
    box TEXT NOT NULL REFERENCES boxes ON DELETE CASCADE,
    public TEXT NOT NULL,
    source TEXT NOT NULL,
    private BLOB,
    until INTEGER NOT NULL,
    PRIMARY KEY (box, public)
  ) STRICT, WITHOUT ROWID;
  `,
];

const stepOf = (db: Database): number =>
  db.query<{ user_version: number }, []>('PRAGMA user_version').get()?.user_version ?? 0;

export const migrate = (db: Database, steps: readonly string[] = STEPS): void => {
  const has = stepOf(db);
  if (has > steps.length) throw new TooNew({ has, knows: steps.length });
  for (let step = has; step < steps.length; step += 1) {
    db.transaction(() => {
      // A command beside the relay may have taken it while this one waited for its turn.
      if (stepOf(db) > step) return;
      db.run(steps[step] ?? '');
      db.run(`PRAGMA user_version = ${step + 1}`);
    }).immediate();
  }
};
