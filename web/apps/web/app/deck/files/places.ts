// How the files window was left, so that it comes back like that: for each terminal and the folder it
// was in then, the files that were read, the folders that are unfolded, and how far both were
// scrolled. Names and numbers, kept in this tab, over a reload too. What a file and a folder hold
// stays in memory: it stands there until the server has said what it is by now.
import type { FileList, FileNames } from '@web/protocol';
import type { FilesAt } from '../nav/place';
import type { DeckId } from '../store/types';
import type { Ends } from './line-ends';

export interface Seen {
  readonly path: string;
  /** So many lines were above what was in sight. */
  readonly top: number;
}

export interface Place {
  /** The folder on top of the tree. */
  readonly dir: string;
  /** The files somebody looked at, the last one first. */
  readonly seen: readonly Seen[];
  /** The first of them is shown. */
  readonly isOpen: boolean;
  readonly unfolded: readonly string[];
  /** Of the tree, in pixels. */
  readonly scroll: number;
  /** The last file that was looked for by name, as it was typed. */
  readonly typed: string;
}

const KEY = 'lol.files';
export const MOST_PLACES = 20;
export const MOST_SEEN = 20;
const MOST_UNFOLDED = 200;

type Kept = readonly (readonly [key: string, place: Place])[];

const keyOf = (of: DeckId, dir: string): string => `${of}\n${dir}`;
const isText = (value: unknown): value is string => typeof value === 'string';
const isRecord = (value: unknown): value is Readonly<Record<string, unknown>> =>
  typeof value === 'object' && value !== null;
const listOf = (value: unknown): readonly unknown[] => (Array.isArray(value) ? value : []);
const amount = (value: unknown): number => Math.max(0, Number.isFinite(value) ? Number(value) : 0);

/** Of an older page, or cut short: what can be read of it. */
const readPlace = (value: unknown): Place | undefined => {
  if (!isRecord(value) || !isText(value.dir)) return undefined;
  const seen = listOf(value.seen).flatMap((each) =>
    isRecord(each) && isText(each.path) ? [{ path: each.path, top: amount(each.top) }] : [],
  );
  return {
    dir: value.dir,
    seen,
    isOpen: value.isOpen === true && seen.length > 0,
    unfolded: listOf(value.unfolded).filter(isText),
    scroll: amount(value.scroll),
    typed: isText(value.typed) ? value.typed : '',
  };
};

/** Where the browser keeps nothing it is kept until the page is loaded again. */
let last = '[]';
const read = (): Kept => {
  try {
    last = sessionStorage.getItem(KEY) ?? '[]';
  } catch {
    // Switched off.
  }
  try {
    return listOf(JSON.parse(last)).flatMap((each) => {
      const [key, place] = listOf(each);
      const known = readPlace(place);
      return isText(key) && known !== undefined ? [[key, known] as const] : [];
    });
  } catch {
    return [];
  }
};
const write = (all: Kept): void => {
  last = JSON.stringify(all.slice(-MOST_PLACES));
  try {
    sessionStorage.setItem(KEY, last);
  } catch {
    // Full or switched off.
  }
};

export const keepPlace = (of: DeckId, dir: string, place: Place): void => {
  const key = keyOf(of, dir);
  write([...read().filter(([each]) => each !== key), [key, place]]);
};

/** `isGone`: that terminal or its server is not there any more, and nobody comes back to it. */
export const dropPlaces = (isGone: (of: DeckId) => boolean): void => {
  const all = read();
  const left = all.filter(([key]) => !isGone(key.slice(0, key.indexOf('\n'))));
  if (left.length < all.length) write(left);
};

export const isUnder = (dir: string, path: string): boolean =>
  path.startsWith(dir === '/' ? '/' : `${dir}/`);

/** The folders one opens on the way from `dir` down to what is at `path`. */
export const between = (dir: string, path: string): readonly string[] => {
  const out: string[] = [];
  for (let end = path.lastIndexOf('/'); end > 0; end = path.lastIndexOf('/', end - 1)) {
    const each = path.slice(0, end);
    if (!isUnder(dir, each)) break;
    out.push(each);
  }
  return out;
};

export const unfold = (place: Place, dirs: readonly string[]): Place => ({
  ...place,
  unfolded: [...new Set([...place.unfolded, ...dirs])].slice(-MOST_UNFOLDED),
});

/** With this file shown, and in the tree. */
export const lookedAt = (place: Place, path: string): Place => {
  const before = place.seen.find((each) => each.path === path);
  const others = place.seen.filter((each) => each !== before);
  const seen = [before ?? { path, top: 0 }, ...others].slice(0, MOST_SEEN);
  return unfold({ ...place, seen, isOpen: true }, between(place.dir, path));
};

/** What the window begins with: as it was left, and in it what is asked for. */
export const placeFor = (of: DeckId, dir: string, at: FilesAt | undefined): Place => {
  const place = read().find(([key]) => key === keyOf(of, dir))?.[1] ?? {
    ...{ dir, seen: [], isOpen: false, unfolded: [], scroll: 0, typed: '' },
  };
  if (at === undefined) return place;
  const isHere = isUnder(place.dir, at.path) || (at.kind === 'dir' && at.path === place.dir);
  // Elsewhere: the repository it is in, or that folder itself.
  const from = isHere ? place : { ...place, dir: at.root };
  if (at.kind === 'file') return lookedAt(from, at.path);
  return unfold({ ...from, isOpen: false }, [...between(from.dir, at.path), at.path]);
};

/** The last few of something. */
const few = <T>(most: number) => {
  const all = new Map<string, T>();
  const key = (box: DeckId, path: string): string => `${box}\n${path}`;
  return {
    of: (box: DeckId, path: string): T | undefined => all.get(key(box, path)),
    keep: (box: DeckId, path: string, value: T): void => {
      all.delete(key(box, path));
      all.set(key(box, path), value);
      const [oldest = ''] = all.keys();
      if (all.size > most) all.delete(oldest);
    },
  };
};

/** A file as it is on the server, for all this page knows. */
export interface Known {
  readonly text: string;
  readonly stamp: string;
  readonly ends: Ends | null;
}

export const texts = few<Known>(8);
export const lists = few<FileList>(200);
/** Each can be some megabytes. */
export const nameLists = few<FileNames>(3);
