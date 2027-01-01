// How the files window stands, and what becomes of it by what somebody does: the files that are
// open, the one in front, the folders that are unfolded. Plain data: `places.ts` keeps it.
import type { FilesSide } from '../nav/place';
import { between, isIn, movedPath } from './paths';

export interface Seen {
  readonly path: string;
  /** So many lines were above what was in sight. */
  readonly top: number;
}

export interface Tab {
  readonly path: string;
  /** It stays until somebody closes it. The one that does not makes room for the next file. */
  readonly isKept: boolean;
  /** Not its text is shown: what is not as in the last commit. */
  readonly isChange: boolean;
}

/** How a file is shown; what is not said stays as it is. */
export type How = Partial<Omit<Tab, 'path'>>;

export interface Place {
  /** The folder on top of the tree. */
  readonly dir: string;
  /** The files somebody looked at, the last one first. */
  readonly seen: readonly Seen[];
  /** The first of them is shown. */
  readonly isOpen: boolean;
  /** As they stand over the file, from left to right. The one that is shown is among them. */
  readonly tabs: readonly Tab[];
  readonly side: FilesSide;
  readonly unfolded: readonly string[];
  /** Of the tree, in pixels. */
  readonly scroll: number;
  /** The last file that was looked for by name, as it was typed. */
  readonly typed: string;
}

export const MOST_SEEN = 20;
export const MOST_TABS = 12;
const MOST_UNFOLDED = 200;

export const freshPlace = (dir: string): Place => ({
  ...{ dir, seen: [], isOpen: false, tabs: [], side: 'tree' },
  ...{ unfolded: [], scroll: 0, typed: '' },
});

/** The file in front. */
export const openIn = ({ isOpen, seen }: Place): string | undefined =>
  isOpen ? seen[0]?.path : undefined;

export const unfold = (place: Place, dirs: readonly string[]): Place => ({
  ...place,
  unfolded: [...new Set([...place.unfolded, ...dirs])].slice(-MOST_UNFOLDED),
});

export const fold = (place: Place, dirs: readonly string[]): Place => ({
  ...place,
  unfolded: place.unfolded.filter((each) => !dirs.includes(each)),
});

/** In front, and in the tree. */
const inFront = (place: Place, path: string): Place => {
  const before = place.seen.find((each) => each.path === path);
  const others = place.seen.filter((each) => each !== before);
  const seen = [before ?? { path, top: 0 }, ...others].slice(0, MOST_SEEN);
  return unfold({ ...place, seen, isOpen: true }, between(place.dir, path));
};

/** With room for one more: the one goes that nobody has looked at for the longest time. */
const roomy = (place: Place): readonly Tab[] => {
  if (place.tabs.length < MOST_TABS) return place.tabs;
  const age = ({ path }: Tab): number => {
    const at = place.seen.findIndex((each) => each.path === path);
    return at < 0 ? place.seen.length : at;
  };
  const oldest = place.tabs.toSorted((a, b) => age(b) - age(a))[0];
  return place.tabs.filter((each) => each !== oldest);
};

/** A tab for it: its own, else the place of the one that passes by, else one after that in front. */
const tabsWith = (place: Place, path: string, how: How): readonly Tab[] => {
  const { tabs } = place;
  if (tabs.some((each) => each.path === path)) {
    return tabs.map((each) => {
      if (each.path !== path) return each;
      const { isKept = false, isChange = each.isChange } = how;
      return { path, isKept: isKept || each.isKept, isChange };
    });
  }
  const { isKept = false, isChange = false } = how;
  const tab: Tab = { path, isKept, isChange };
  const passing = tabs.findIndex((each) => !each.isKept);
  if (passing >= 0) return tabs.with(passing, tab);
  const others = roomy(place);
  const front = others.findIndex((each) => each.path === openIn(place));
  return others.toSpliced(front < 0 ? others.length : front + 1, 0, tab);
};

/** With this file shown: in a tab that passes by, if nobody says otherwise. */
export const shown = (place: Place, path: string, how: How = {}): Place =>
  inFront({ ...place, tabs: tabsWith(place, path, how) }, path);

/** Its tab stays from now on. */
export const kept = (place: Place, path: string): Place => ({
  ...place,
  tabs: place.tabs.map((each) => (each.path === path ? { ...each, isKept: true } : each)),
});

/** Without these tabs. When the file in front was one of them the one before it is shown again. */
const without = (place: Place, isClosed: (path: string) => boolean): Place => {
  const tabs = place.tabs.filter(({ path }) => !isClosed(path));
  const front = openIn(place);
  if (front === undefined || !isClosed(front)) return { ...place, tabs };
  const next = place.seen.find(({ path }) => tabs.some((each) => each.path === path))?.path;
  const path = next ?? tabs.at(-1)?.path;
  return path === undefined ? { ...place, tabs, isOpen: false } : inFront({ ...place, tabs }, path);
};

export const closed = (place: Place, path: string): Place =>
  without(place, (each) => each === path);

/** This file or folder is called otherwise now, and so is all that is in it. */
export const moved = (place: Place, was: string, now: string): Place => {
  const to = (path: string): string => movedPath(path, was, now);
  const isNew = (path: string): boolean => !isIn(now, path);
  // What was seen under the new name before is another file by now, and gone.
  const seen = place.seen.filter(({ path }) => isIn(was, path) || isNew(path));
  const tabs = place.tabs.filter(({ path }) => isIn(was, path) || isNew(path));
  return {
    ...place,
    dir: to(place.dir),
    seen: seen.map((each) => ({ ...each, path: to(each.path) })),
    tabs: tabs.map((each) => ({ ...each, path: to(each.path) })),
    unfolded: [...new Set(place.unfolded.map(to))],
  };
};

/** This file or folder is not there any more. */
export const gone = (place: Place, path: string): Place => {
  const isGone = (each: string): boolean => isIn(path, each);
  const left = without(place, isGone);
  return {
    ...left,
    seen: left.seen.filter((each) => !isGone(each.path)),
    unfolded: left.unfolded.filter((each) => !isGone(each)),
  };
};
