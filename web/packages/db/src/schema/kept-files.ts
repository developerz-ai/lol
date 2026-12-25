// The scripts and stylesheets of the last builds. While a new version rolls out, a page may come
// from one replica and ask the other one for its files; a tab may be open since the version before.
// This is the one place that both replicas read. Nothing of a person is in here.
import { bytes, entity, text, timestamp, uuid } from '@ultimat3/entity';

export const keptFiles = entity('kept_files', {
  columns: {
    id: uuid().primaryKey(),
    key: text({ max: 500 }).unique(),
    /** Its size, type and checksum, as JSON: asked for far more often than the bytes. */
    facts: text(),
    body: bytes(),
    storedAt: timestamp().defaultNow(),
  },
});

export type KeptFile = typeof keptFiles.$row;
