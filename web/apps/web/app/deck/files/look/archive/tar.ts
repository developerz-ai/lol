// What is in a tar: heads of 512 bytes, each followed by the file it is of. There is no list, so the
// heads are gone through one by one. What one has no room for stands in an entry of its own before it.
// https://pubs.opengroup.org/onlinepubs/9799919799/utilities/pax.html and, for `L`, `K` and `S`,
// https://www.gnu.org/software/tar/manual/html_node/Standard.html
import type { Bytes } from '../source';
import type { End, Item } from './held';
import { type Tape, turns } from './tape';

export const BLOCK = 512;
/** The longest one a zip can have. */
const MOST_NAME = 65_535;

export interface Bounds {
  readonly files: number;
  /** Of all names together. */
  readonly letters: number;
  /** Bytes of what stands beside the files and says more of them: names, times, what a Mac adds. */
  readonly said: number;
}
/** Names are read as far as of a zip: `MOST_LIST` there. Of the rest it is 320 bytes for each file. */
export const BOUNDS: Bounds = {
  files: 100_000,
  letters: 16 * 1024 * 1024,
  said: 32 * 1024 * 1024,
};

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
  /** With its holes. */
  readonly real?: number | undefined;
}

const decoder = new TextDecoder();
const letters = new TextDecoder('latin1');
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
  let high = 0;
  for (let at = 0; at < BLOCK; at += 1) {
    const byte = at < SUM.at || at >= SUM.at + SUM.length ? (block[at] ?? 0) : 0;
    sum += byte;
    if (byte > 127) high += 1;
  }
  const said = numberAt(block, SUM.at, SUM.length);
  // Some old programs took a byte for a number with a sign. Of nothing but zeros the sum would be right
  // where nothing is written either.
  return sum > SUM.length * 32 && (said === sum || said === sum - 256 * high);
};

const HOLES = 'GNU.sparse.';
/** What is of interest; the last one stands for all that begin like that. */
const KEYS = [
  'path',
  'linkpath',
  'size',
  `${HOLES}name`,
  `${HOLES}realsize`,
  `${HOLES}size`,
  HOLES,
] as const;
/** So many are read before anybody looks at the clock. */
const MANY = 4096;

/** `30 path=a/b.txt` and a line end, where 30 is how long all of that is; and so on. */
export const recordsIn = async (
  bytes: Bytes,
  turn: () => Promise<void>,
): Promise<ReadonlyMap<string, string>> => {
  // One letter for each byte, and nothing is made of a record that nobody asks for: there can be 200,000
  // in a megabyte.
  const text = letters.decode(bytes);
  const found = new Map<string, readonly [from: number, to: number]>();
  let count = 0;
  for (let at = 0; at < text.length; ) {
    const blank = text.indexOf(' ', at);
    // A number has no more digits than that, and what has none ends here.
    if (blank < 0 || blank - at > 8) break;
    const length = Number(text.slice(at, blank));
    if (!Number.isInteger(length) || at + length <= blank || at + length > text.length) break;
    const next = at + length;
    for (const key of KEYS) {
      const end = blank + 1 + key.length;
      if (!text.startsWith(key, blank + 1) || (key !== HOLES && text[end] !== '=')) continue;
      if (end < next) found.set(key, [end + 1, next - 1]);
      break;
    }
    at = next;
    count += 1;
    if (count % MANY === 0) await turn();
  }
  return new Map(
    [...found].map(([key, [from, to]]) => [key, decoder.decode(bytes.subarray(from, to))]),
  );
};

const sizeIn = (digits = ''): number | undefined =>
  /^\d{1,15}$/.test(digits) ? Number(digits) : undefined;

const saidIn = async (bytes: Bytes, turn: () => Promise<void>): Promise<Said> => {
  const records = await recordsIn(bytes, turn);
  return {
    // One without a value takes back what was said before.
    name: records.get('GNU.sparse.name') || records.get('path') || undefined,
    to: records.get('linkpath') || undefined,
    size: sizeIn(records.get('size')),
    hasHoles: [...records.keys()].some((key) => key.startsWith(HOLES)) || undefined,
    real: sizeIn(records.get('GNU.sparse.realsize') ?? records.get('GNU.sparse.size')),
  };
};

/** Those that are said now, over those from before. */
const over = (before: Said, now: Said): Said => ({
  name: now.name ?? before.name,
  to: now.to ?? before.to,
  size: now.size ?? before.size,
  hasHoles: now.hasHoles ?? before.hasHoles,
  real: now.real ?? before.real,
});

/** No file, but words on the next one, or on all; `X` is Solaris's own. */
const SAYS_MORE = /[LKxgX]/;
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

const nameIn = (head: Bytes): string => {
  const name = textAt(head, 0, 100);
  // GNU's own kind has other things there.
  const folder = textAt(head, 257, 6) === 'ustar' ? textAt(head, 345, 155) : '';
  return folder === '' ? name : `${folder}/${name}`;
};

const padding = (size: number): number => (BLOCK - (size % BLOCK)) % BLOCK;

/** A file with holes says where they are, and goes on doing so for as many blocks as it needs. */
const passHoles = async (tape: Tape, head: Bytes): Promise<void> => {
  for (let goesOn = head[482] ?? 0; goesOn !== 0; ) goesOn = (await tape.take(BLOCK))[504] ?? 0;
};

export const readTar = async (
  tape: Tape,
  most: Bounds = BOUNDS,
): Promise<{ readonly entries: readonly Entry[]; readonly end: End }> => {
  const entries: Entry[] = [];
  const turn = turns();
  let [lettersLeft, saidLeft] = [most.letters, most.said];
  /** Of all files that come. */
  let always: Said = {};
  /** Of the next one: in GNU's own way, and as POSIX has it, which is taken where both are there. */
  let long: Said = {};
  let next: Said = {};
  for (;;) {
    await turn();
    if (entries.length >= most.files || lettersLeft <= 0) return { entries, end: 'more' };
    const block = await tape.take(BLOCK);
    if (block.length < BLOCK) {
      return { entries, end: block.length > 0 && tape.end === 'all' ? 'cut' : tape.end };
    }
    if (block.every((byte) => byte === 0)) return { entries, end: 'all' };
    const packed = isHead(block) ? numberAt(block, 124, 12) : undefined;
    if (packed === undefined) return { entries, end: 'cut' };
    const type = String.fromCharCode(block[156] ?? 0);
    if (SAYS_MORE.test(type)) {
      saidLeft -= packed;
      // Without it the next file would have another name, or another size.
      if (saidLeft < 0) return { entries, end: 'more' };
      const content = await tape.take(packed);
      if (content.length < packed) return { entries, end: tape.end === 'more' ? 'more' : 'cut' };
      await tape.skip(padding(packed));
      if (type === 'L' || type === 'K') {
        const words = textAt(content, 0, content.length);
        if (words !== '') long = over(long, type === 'L' ? { name: words } : { to: words });
      } else if (type === 'g') always = over(always, await saidIn(content, turn));
      else next = over(next, await saidIn(content, turn));
      continue;
    }
    const about = over(over(always, long), next);
    [long, next] = [{}, {}];
    if (type === 'S') await passHoles(tape, block);
    const name = (about.name ?? nameIn(block)).slice(0, MOST_NAME);
    const to = (about.to ?? textAt(block, 157, 100)).slice(0, MOST_NAME);
    const is = KINDS[type] ?? (name.endsWith('/') ? 'folder' : 'file');
    // A link has its file with it only where that is said beside it.
    const follows = HEAD_ONLY.test(type) ? (about.size ?? 0) : (about.size ?? packed);
    // Of one with holes, with them.
    const size = type === 'S' ? (numberAt(block, 483, 12) ?? 0) : (about.real ?? follows);
    const entry: Entry = { name, is, size: is === 'folder' ? 0 : size };
    lettersLeft -= name.length + (is === 'link' ? to.length : 0);
    if (is === 'link') entries.push({ ...entry, to });
    else if (is === 'file' && !about.hasHoles) entries.push({ ...entry, at: tape.at });
    else entries.push(entry);
    await tape.skip(follows + padding(follows));
  }
};
