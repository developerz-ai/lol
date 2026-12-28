// Which archive it is, by its first bytes, and what is in it. A zip has a list at its end, so a large
// one is there at once. A tar is gone through head by head, and one in a gzip from its beginning on.
import { because } from '../errors';
import { sniff } from '../sniff';
import type { Progress, Source } from '../source';
import { openZip, type Entry as Zipped } from '../zip';
import { type Held, type Item, partOf } from './held';
import {
  FileTape,
  firstOf,
  kept,
  MOST_READ,
  MOST_UNPACKED,
  PackedTape,
  piecesOf,
  type Unpacking,
} from './tape';
import { BLOCK, BOUNDS, type Entry, isHead, readTar } from './tar';

export interface Opening {
  readonly source: Source;
  readonly signal: AbortSignal;
  readonly progress: Progress;
}

const ZIP_HEAD = 0x04034b50;
const ZIP_HEAD_LENGTH = 30;
const [STORED, DEFLATED] = [0, 8];
/** What else a zip can be packed with, by its number: https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT */
const METHODS: Readonly<Record<number, string>> = {
  9: 'Deflate64',
  12: 'bzip2',
  14: 'LZMA',
  93: 'zstd',
  95: 'xz',
  98: 'PPMd',
};

/** Nothing more is asked for when `job` is done. */
const reading = async <T>(tape: PackedTape, job: (tape: PackedTape) => Promise<T>): Promise<T> => {
  try {
    return await job(tape);
  } finally {
    tape.close();
  }
};

const zipItem = (source: Source, entry: Zipped): Item => {
  const { name, size, packed, method, isLocked, at } = entry;
  if (name.endsWith('/')) return { name, is: 'folder' };
  const read: Item['read'] = async (most, signal) => {
    if (isLocked) throw because('locked');
    if (method !== STORED && method !== DEFLATED) {
      throw because('packing', { name: METHODS[method] ?? `#${method}` });
    }
    // Its names are as long as this head says, and not as long as in the list.
    const bytes = await source.read(at, ZIP_HEAD_LENGTH);
    const head = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
    if (bytes.length < ZIP_HEAD_LENGTH || head.getUint32(0, true) !== ZIP_HEAD) {
      throw because('broken');
    }
    const start = at + ZIP_HEAD_LENGTH + head.getUint16(26, true) + head.getUint16(28, true);
    if (method === STORED) {
      return partOf(await source.read(start, Math.min(packed, most)), packed, most);
    }
    // Not by the zip's own way, which takes all of an entry or nothing: of a log of a gigabyte the
    // beginning is enough.
    const pieces = piecesOf(source, start, start + packed);
    const tape = new PackedTape(pieces, { format: 'deflate-raw', most: most + 1, signal });
    return reading(tape, () => firstOf(tape, most));
  };
  return { name, is: 'file', size, read };
};

const inZip = async (source: Source): Promise<Held> => {
  const { entries, more, isCut } = await openZip(source);
  return {
    is: 'many',
    items: entries.slice(0, BOUNDS.files).map((entry) => zipItem(source, entry)),
    end: more || entries.length > BOUNDS.files ? 'more' : isCut ? 'cut' : 'all',
  };
};

const tarItem = (entry: Entry, readAt: (at: number) => NonNullable<Item['read']>): Item => {
  const { at, ...item } = entry;
  return at === undefined ? item : { ...item, read: readAt(at) };
};

const inTar = async ({ source, progress }: Opening): Promise<Held> => {
  const { entries, end } = await readTar(new FileTape(source, await source.size(), progress));
  const items = entries.map((entry) =>
    tarItem(entry, (at) => async (most) => {
      const bytes = await source.read(at, Math.min(entry.size, most));
      return partOf(bytes, entry.size, most);
    }),
  );
  return { is: 'many', items, end };
};

/** `app.log` of `app.log.gz`. */
const unpackedName = (name: string): string =>
  name.replace(/\.tgz$/i, '.tar').replace(/\.gz$/i, '');

const inGzip = async ({ source, signal, progress }: Opening): Promise<Held> => {
  const size = await source.size();
  // What came over the line for the list is there when something in it is opened.
  const pieces = kept(piecesOf(source, 0, size));
  const through = <T>(how: Omit<Unpacking, 'format'>, job: (tape: PackedTape) => Promise<T>) =>
    reading(new PackedTape(pieces(), { format: 'gzip', ...how }), job);
  const isTar = await through({ most: BLOCK, signal }, async (tape) =>
    isHead(await tape.take(BLOCK)),
  );
  if (!isTar) {
    const read: Item['read'] = (most, until) =>
      through({ most: most + 1, signal: until }, (tape) => firstOf(tape, most));
    return { is: 'one', item: { name: unpackedName(source.name), is: 'file', read } };
  }
  const onPacked = (packed: number): void => progress(packed, size);
  const bounds = { most: MOST_UNPACKED, mostPacked: MOST_READ, signal, onPacked };
  const { entries, end } = await through(bounds, readTar);
  const items = entries.map((entry) =>
    tarItem(entry, (at) => (most, until) => {
      const length = Math.min(entry.size, most);
      return through({ most: at + length, signal: until }, async (tape) => {
        await tape.skip(at);
        return partOf(await tape.take(length), entry.size, most);
      });
    }),
  );
  return { is: 'many', items, end };
};

/** `undefined`: it is none, or one that is not read here. */
export const openArchive = async (opening: Opening): Promise<Held | undefined> => {
  const { source } = opening;
  const head = await source.head();
  // Before its first signs are looked at: they are those of the first name in it.
  if (isHead(head.subarray(0, BLOCK))) return inTar(opening);
  const { called } = sniff(head);
  if (called === 'ZIP') return inZip(source);
  return called === 'gzip' ? inGzip(opening) : undefined;
};
