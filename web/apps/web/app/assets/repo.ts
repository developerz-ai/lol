// The rows of the kept build files.
import { db as client } from '@ultimat3/db';
import { db, type KeptFile, sql } from '@web/db';

export type { KeptFile };

export interface FileFacts {
  readonly key: string;
  readonly facts: string;
  readonly storedAt: Date;
}

export const fileAt = (key: string): Promise<KeptFile | null> => db.keptFiles.where({ key }).one();

/** Up to `limit` files under `prefix`, after the key `after`, in the order of their keys. */
export const factsUnder = (
  prefix: string,
  after: string,
  limit: number,
): Promise<readonly FileFacts[]> =>
  // By hand, because the handle would fetch every file's bytes with it.
  client().query<FileFacts>(sql`
    select key, facts, stored_at as "storedAt" from kept_files
    where starts_with(key, ${prefix}) and key > ${after}
    order by key limit ${limit}`);

export const factsAt = (key: string): Promise<FileFacts | null> =>
  client().one<FileFacts>(
    sql`select key, facts, stored_at as "storedAt" from kept_files where key = ${key}`,
  );

/**
 * Two replicas that start at once write the same file: the later one wins. `returning: false`, or
 * Postgres sends every file straight back.
 */
export async function keepFile(file: Omit<KeptFile, 'id'>): Promise<void> {
  await db.keptFiles.upsertAll([file], { onConflict: ['key'], returning: false });
}

export const dropFile = (key: string): Promise<number> => db.keptFiles.where({ key }).deleteAll();
