// What is in a tar: heads of 512 bytes, each followed by the file it is of. There is no list, so the
// heads are gone through one by one. What one has no room for stands in an entry of its own before it.
// https://pubs.opengroup.org/onlinepubs/9799919799/utilities/pax.html and, for `L`, `K` and `S`,
// https://www.gnu.org/software/tar/manual/html_node/Standard.html
import type { Bytes } from '../source';
import type { End, Item } from './held';
import type { Tape } from './tape';

export const BLOCK = 512;
/** Of what is said of one file: names, and what some programs add. More than that is passed over. */
const MOST_SAID = 1024 * 1024;

export interface Bounds {
  readonly files: number;
  /** Of all names together. */
  readonly letters: number;
}
/** The list of a zip is read as far: `MOST_LIST` there. */
export const BOUNDS: Bounds = { files: 100_000, letters: 16 * 1024 * 1024 };

export interface Entry extends Omit<Item, 'read'> {
  readonly size: number;
  /** Where its content begins; there is none that could be shown of a link or a device. */
  readonly at?: number;
}

/** What the entries before a file say of it. */
interface Said {
  readonly name?: string | undefined;
  readonly to?: string | undefined;
  readonly size?: number | undefined;
  /** Its holes are left out, and where they are stands in its content. */
  readonly hasHoles?: boolean | undefined;
}

const decoder = new TextDecoder();
/** As far as the zero it ends with. */
const textAt = (block: Uint8Array, at: number, length: number): string => {
  const field = block.subarray(at, at + length);
  const end = field.indexOf(0);
  return decoder.decode(end < 0 ? field : field.subarray(0, end));
};

/** In digits to the base of eight, or, for what is too large for them, as bytes behind an `80`. */
const numberAt = (block: Uint8Array, at: number, length: number): number | undefined => {
  const field = block.subarray(at, at + length);
  const isBytes = field[0] === 0x80;
  const digits = textAt(field, 0, length).trim();
  if (!isBytes && !/^[0-7]*$/.test(digits)) return undefined;
  const value = isBytes
    ? field.subarray(1).reduce((sum, byte) => sum * 256 + byte, 0)
    : Number.parseInt(digits || '0', 8);
  return Number.isSafeInteger(value) ? value : undefined;
};

/** Its bytes are added up in it, those of the sum taken for blanks. */
const SUM = { at: 148, length: 8 };
export const isHead = (block: Uint8Array): boolean => {
  if (block.length < BLOCK) return false;
  let sum = SUM.length * 32;
  for (let at = 0; at < BLOCK; at += 1) {
    if (at < SUM.at || at >= SUM.at + SUM.length) sum += block[at] ?? 0;
  }
  // Of nothing but zeros it would be right where nothing is written either.
  return sum > SUM.length * 32 && numberAt(block, SUM.at, SUM.length) === sum;
};

/** `30 path=a/b.txt` and a line end, where 30 is how long all of that is; and so on. */
export const recordsIn = (bytes: Bytes): ReadonlyMap<string, string> => {
  const records = new Map<string, string>();
  for (let at = 0; at < bytes.length; ) {
    const blank = bytes.indexOf(32, at);
    // A number has no more digits than that, and what has none ends here.
    if (blank < 0 || blank - at > 8) break;
    const length = Number(decoder.decode(bytes.subarray(at, blank)));
    if (!Number.isInteger(length) || at + length <= blank || at + length > bytes.length) break;
    const record = decoder.decode(bytes.subarray(blank + 1, at + length - 1));
    const equals = record.indexOf('=');
    if (equals > 0) records.set(record.slice(0, equals), record.slice(equals + 1));
    at += length;
  }
  return records;
};

const saidIn = (bytes: Bytes): Said => {
  const records = recordsIn(bytes);
  const size = records.get('size') ?? '';
  const hasHoles = [...records.keys()].some((key) => key.startsWith('GNU.sparse.'));
  return {
    // One without a value takes back what was said before.
    name: records.get('GNU.sparse.name') || records.get('path') || undefined,
    to: records.get('linkpath') || undefined,
    size: /^\d{1,15}$/.test(size) ? Number(size) : undefined,
    hasHoles: hasHoles || undefined,
  };
};

/** Those that are said now, over those from before. */
const over = (before: Said, now: Said): Said => ({
  ...before,
  ...Object.fromEntries(Object.entries(now).filter(([, value]) => value !== undefined)),
});

/** Links, devices, folders and pipes: whatever their size says, nothing follows them. */
const HEAD_ONLY = /[1-6]/;
const KINDS: Readonly<Record<string, Item['is']>> = {
  1: 'link',
  2: 'link',
  3: 'other',
  4: 'other',
  5: 'folder',
  6: 'other',
  // Of GNU: a folder with a list of what was in it, a file with holes, one from another volume, and
  // the name of the volume.
  D: 'folder',
  S: 'other',
  M: 'other',
  V: 'other',
};

interface Head {
  readonly type: string;
  readonly name: string;
  readonly to: string;
  readonly size: number;
}

const headIn = (block: Bytes): Head | undefined => {
  const size = numberAt(block, 124, 12);
  if (!isHead(block) || size === undefined) return undefined;
  const name = textAt(block, 0, 100);
  // GNU's own kind has other things there.
  const folder = textAt(block, 257, 6) === 'ustar' ? textAt(block, 345, 155) : '';
  return {
    type: String.fromCharCode(block[156] ?? 0),
    name: folder === '' ? name : `${folder}/${name}`,
    to: textAt(block, 157, 100),
    size,
  };
};

const padding = (size: number): number => (BLOCK - (size % BLOCK)) % BLOCK;

/** The content of an entry that says something of the next one. */
const contentOf = async (tape: Tape, size: number): Promise<Bytes> => {
  const content = size > MOST_SAID ? new Uint8Array(0) : await tape.take(size);
  await tape.skip(size - content.length + padding(size));
  return content;
};

/** A file with holes says where they are, and goes on doing so for as many blocks as it needs. */
const passHoles = async (tape: Tape, head: Bytes): Promise<void> => {
  for (let goesOn = head[482] ?? 0; goesOn !== 0; ) goesOn = (await tape.take(BLOCK))[504] ?? 0;
};

export const readTar = async (
  tape: Tape,
  bounds: Bounds = BOUNDS,
): Promise<{ readonly entries: readonly Entry[]; readonly end: End }> => {
  const entries: Entry[] = [];
  let letters = 0;
  /** Of all files that come. */
  let always: Said = {};
  let next: Said = {};
  for (;;) {
    if (entries.length >= bounds.files || letters >= bounds.letters)
      return { entries, end: 'more' };
    const block = await tape.take(BLOCK);
    if (block.length < BLOCK) {
      return { entries, end: block.length > 0 && tape.end === 'all' ? 'cut' : tape.end };
    }
    if (block.every((byte) => byte === 0)) return { entries, end: 'all' };
    const head = headIn(block);
    if (head === undefined) return { entries, end: 'cut' };
    const { type } = head;
    if (type === 'L' || type === 'K') {
      const words = textAt(await contentOf(tape, head.size), 0, MOST_SAID);
      if (words !== '') next = over(next, type === 'L' ? { name: words } : { to: words });
    } else if (type === 'x' || type === 'g') {
      const said = saidIn(await contentOf(tape, head.size));
      if (type === 'x') next = over(next, said);
      else always = over(always, said);
    } else {
      const { name = head.name, to = head.to, size = head.size, hasHoles } = over(always, next);
      next = {};
      if (type === 'S') await passHoles(tape, block);
      const known = KINDS[type];
      const is = known ?? (name.endsWith('/') ? 'folder' : 'file');
      // Of one with holes, with them.
      const large = type === 'S' ? (numberAt(block, 483, 12) ?? 0) : 0;
      const entry: Entry = { name, is, size: is === 'file' ? size : large };
      letters += name.length + (is === 'link' ? to.length : 0);
      if (is === 'link') entries.push({ ...entry, to });
      else if (is === 'file' && !hasHoles) entries.push({ ...entry, at: tape.at });
      else entries.push(entry);
      if (!HEAD_ONLY.test(type)) await tape.skip(size + padding(size));
    }
  }
};
