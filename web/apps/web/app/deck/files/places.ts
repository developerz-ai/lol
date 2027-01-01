// How the files window was left, so that it comes back like that: for each terminal and the folder it
// was in then, the files that were read, the folders that are unfolded, and how far both were
// scrolled. Names and numbers, kept in this tab, over a reload too; `moves.ts` has what changes them.
// What a file and a folder hold stays in memory: it stands there until the server has said what it
// is by now.
import type { FileList, FileNames, TextPart } from '@web/protocol';
import type { FilesAt, FilesSide } from '../nav/place';
import type { DeckId } from '../store/types';
import type { Ends, Shown } from './line-ends';
import { freshPlace, openIn, type Place, shown, type Tab, unfold } from './moves';
import { between, isIn, movedPath } from './paths';

const KEY = 'lol.files';
export const MOST_PLACES = 20;

type Kept = readonly (readonly [key: string, place: Place])[];

const keyOf = (of: DeckId, dir: string): string => `${of}\n${dir}`;
const isText = (value: unknown): value is string => typeof value === 'string';
const isRecord = (value: unknown): value is Readonly<Record<string, unknown>> =>
  typeof value === 'object' && value !== null;
const listOf = (value: unknown): readonly unknown[] => (Array.isArray(value) ? value : []);
const amount = (value: unknown): number => Math.max(0, Number.isFinite(value) ? Number(value) : 0);

const SIDES: readonly FilesSide[] = ['tree', 'changes', 'search'];

const readTabs = (value: unknown): readonly Tab[] =>
  listOf(value).flatMap((each) =>
    isRecord(each) && isText(each.path)
      ? [{ path: each.path, isKept: each.isKept === true, isChange: each.isChange === true }]
      : [],
  );

/** Of an older page, or cut short: what can be read of it. */
const readPlace = (value: unknown): Place | undefined => {
  if (!isRecord(value) || !isText(value.dir)) return undefined;
  const seen = listOf(value.seen).flatMap((each) =>
    isRecord(each) && isText(each.path) ? [{ path: each.path, top: amount(each.top) }] : [],
  );
  const place: Place = {
    dir: value.dir,
    seen,
    isOpen: value.isOpen === true && seen.length > 0,
    tabs: readTabs(value.tabs),
    side: SIDES.find((each) => each === value.side) ?? 'tree',
    unfolded: listOf(value.unfolded).filter(isText),
    scroll: amount(value.scroll),
    typed: isText(value.typed) ? value.typed : '',
  };
  // A page before this one had no tabs: the file that was shown has one.
  const front = openIn(place);
  if (front === undefined || place.tabs.some(({ path }) => path === front)) return place;
  return { ...place, tabs: [...place.tabs, { path: front, isKept: false, isChange: false }] };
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

/** What the window begins with: as it was left, and in it what is asked for. */
export const placeFor = (of: DeckId, dir: string, at: FilesAt | undefined): Place => {
  const place = read().find(([key]) => key === keyOf(of, dir))?.[1] ?? freshPlace(dir);
  if (at === undefined) return place;
  // Elsewhere: the repository it is in, or that folder itself.
  const near = isIn(place.dir, at.path) ? place : { ...place, dir: at.root };
  if (at.kind === 'file') return shown(near, at.path, { isChange: at.isChange === true });
  return unfold({ ...near, isOpen: false }, [...between(near.dir, at.path), at.path]);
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
    /** This file or folder is called otherwise now; without `now` it is gone. */
    move: (box: DeckId, was: string, now: string | undefined): void => {
      for (const [each, value] of [...all]) {
        const path = each.slice(box.length + 1);
        if (!each.startsWith(`${box}\n`) || !isIn(was, path)) continue;
        all.delete(each);
        if (now !== undefined) all.set(key(box, movedPath(path, was, now)), value);
      }
    },
  };
};

/** A file as it is on the server, for all this page knows. */
export interface Known extends Shown<Ends | null> {
  readonly stamp: string;
  /** It is too large to be here as a whole: which part of it this is. It can only be read. */
  readonly part?: TextPart | undefined;
}

/** Whether the line of this number is here; past the end of the file it is the last one. */
export const holds = ({ text, part }: Known, line: number): boolean => {
  if (part === undefined) return true;
  if (line < part.line) return false;
  return part.to >= part.size || line - part.line < text.split('\n').length;
};

export const texts = few<Known>(8);
export const lists = few<FileList>(200);
/** Each can be some megabytes. */
export const nameLists = few<FileNames>(3);
