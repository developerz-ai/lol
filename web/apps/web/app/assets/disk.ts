// A disk in Postgres, for the files of the last builds and nothing else: `assets.retain` in
// app.config.ts needs one that every replica reads, and this hub has no other shared storage.
// What a disk has to refuse and how is the framework's memory disk's; it holds one file at a time.
import { frozenClock, pageOf } from '@ultimat3/core';
import {
  assertSafeKey,
  assertStreamRange,
  memoryStorageDriver,
  objectNotFound,
  resolveListLimit,
  type StorageDriver,
  type StorageObject,
} from '@ultimat3/storage';
import { dropFile, type FileFacts, factsAt, factsUnder, fileAt, keepFile } from './repo';

const NAME = 'postgres';
/** The largest file of a build is far below; one above is served by its own build's replicas. */
const FILE_MAX_BYTES = 8 * 1024 * 1024;

/** A memory disk whose clock stands still. No address of it is ever given away. */
function oneFile(at: Date) {
  const disk = memoryStorageDriver({
    clock: frozenClock(at.toISOString()),
    maxPutBytes: FILE_MAX_BYTES,
    signingSecret: crypto.randomUUID() + crypto.randomUUID(),
  });
  disk.registerAs?.(NAME);
  return disk;
}

type OneFile = ReturnType<typeof oneFile>;

const objectOf = ({ key, facts, storedAt }: FileFacts): StorageObject => ({
  ...(JSON.parse(facts) as Omit<StorageObject, 'key' | 'lastModified'>),
  key,
  lastModified: new Date(storedAt),
});

/** The stored file on a disk of its own. */
async function loaded(key: string): Promise<OneFile> {
  const row = await fileAt(assertSafeKey(key));
  if (row === null) throw objectNotFound(NAME, key);
  const disk = oneFile(row.storedAt);
  const { contentType, cacheControl, metadata } = objectOf(row);
  await disk.put(key, row.body, { contentType, cacheControl, metadata });
  return disk;
}

/** Runs a write on a disk of its own, then stores what it left there. */
async function kept(
  disk: OneFile,
  write: (disk: OneFile) => Promise<StorageObject>,
): Promise<StorageObject> {
  const object = await write(disk);
  const { key, lastModified, ...facts } = object;
  await keepFile({
    key,
    facts: JSON.stringify(facts),
    body: disk.objects().get(key) ?? new Uint8Array(),
    storedAt: lastModified ?? new Date(),
  });
  return object;
}

export const postgresDisk = (): StorageDriver => ({
  name: NAME,
  put: (key, body, options) => kept(oneFile(new Date()), (disk) => disk.put(key, body, options)),
  putStream: (key, body, options) =>
    kept(oneFile(new Date()), (disk) => disk.putStream(key, body, options)),
  copy: async (from, to, options) =>
    kept(await loaded(from), (disk) => disk.copy(from, assertSafeKey(to), options)),
  get: async (key, options) => (await loaded(key)).get(key, options),
  stream: async (key, options) => (await loaded(key)).stream(key, options),
  async streamRange(key, range, options) {
    assertSafeKey(key);
    assertStreamRange(NAME, range);
    return (await loaded(key)).streamRange(key, range, options);
  },
  async stat(key) {
    const row = await factsAt(assertSafeKey(key));
    return row === null ? undefined : objectOf(row);
  },
  exists: async (key) => (await factsAt(assertSafeKey(key))) !== null,
  async delete(key) {
    await dropFile(assertSafeKey(key));
  },
  async list(options) {
    const limit = resolveListLimit(options?.limit);
    const rows = await factsUnder(options?.prefix ?? '', options?.cursor ?? '', limit + 1);
    const page = rows.slice(0, limit).map(objectOf);
    return pageOf(page, rows.length > limit ? (page.at(-1)?.key ?? null) : null);
  },
  signedUrl: (key, options) => oneFile(new Date()).signedUrl(key, options),
});
