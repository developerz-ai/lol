// What the files window shows and how it was left: which files are open and which one is in front,
// what of the tree is unfolded, where one had scrolled to. All of it is kept as it changes, so that
// the window comes back like that. No markup and no server in here.
import { createMemo, createSignal, onCleanup, untrack } from 'solid-js';
import type { FilesSide, Sheet } from '../nav/place';
import { draftOf } from './drafts';
import type { Goto } from './file-view';
import {
  closed,
  fold,
  gone,
  type How,
  kept,
  moved,
  openIn,
  type Place,
  shown,
  unfold,
} from './moves';
import { above } from './paths';
import { keepPlace, placeFor } from './places';

export type FilesSheet = Extract<Sheet, { readonly name: 'files' }>;

/** The file in front. Another object is another view of it, drawn from the start. */
export interface Front {
  readonly path: string;
  readonly isChange: boolean;
  readonly turn: number;
}

export interface Ask extends How {
  /** From 1: marked, and in sight. */
  readonly line?: number | undefined;
  /** The file gets the keys; `quiet`: it goes to the line, and the keys stay where they are. */
  readonly keys?: 'file' | 'quiet' | undefined;
  /** It was made a moment ago, to be written. */
  readonly isNew?: true | undefined;
  /** To its last change: they come from the file after it. */
  readonly isBack?: true | undefined;
}

/** Scrolling is told all the time, and kept when it comes to rest. */
const REST_MS = 200;

export const createFilesState = (
  sheet: FilesSheet,
  later: (run: () => void, ms: number) => () => void,
) => {
  const { box, of, dir: from, at, find } = sheet;
  /** With something not saved in it the file in front keeps its tab, however one came to it. */
  const withTab = (was: Place): Place => {
    const path = openIn(was);
    return path !== undefined && draftOf(box, path) !== undefined ? kept(was, path) : was;
  };
  const begins = (() => {
    const place = placeFor(of, from, at);
    // Somebody who comes by a path or for a name wants the tree, whatever stood there the last time.
    const usual = at?.isChange === true ? 'changes' : at || find ? 'tree' : place.side;
    return withTab({ ...place, side: sheet.side ?? usual });
  })();
  keepPlace(of, from, begins);
  const [place, setPlace] = createSignal<Place>(begins);
  /** Beside the signal, which tells what was done a moment ago only once it is drawn. */
  let now: Place = begins;
  const change = (next: (was: Place) => Place): void => {
    now = next(now);
    keepPlace(of, from, now);
    setPlace(now);
  };
  const open = createMemo(() => openIn(place()));
  const folders = createMemo(() => place().unfolded);

  /** What somebody asked for by its name, or comes back to: it has the keys. */
  const [to, setTo] = createSignal<Goto | undefined>(
    (() => {
      const path = openIn(begins);
      const isElsewhere = find === true || begins.side === 'search';
      return path === undefined || isElsewhere ? undefined : { path, line: at?.line };
    })(),
  );
  /** Rises when the file that is in front is to be drawn from the start. */
  const [turn, setTurn] = createSignal(0);
  const front = createMemo(
    (): Front | undefined => {
      const path = open();
      const tab = place().tabs.find((each) => each.path === path);
      if (path === undefined) return undefined;
      return { path, isChange: tab?.isChange === true, turn: turn() };
    },
    {
      equals: (a, b) => a?.path === b?.path && a?.isChange === b?.isChange && a?.turn === b?.turn,
    },
  );

  /** Scrolled to since it was kept: the tree, and the first file. */
  let scrolled: { readonly tree?: number; readonly file?: number } = {};
  const withScrolled = (was: Place): Place => {
    const [first, ...others] = was.seen;
    const { tree = was.scroll, file } = scrolled;
    const seen = first && file !== undefined ? [{ ...first, top: file }, ...others] : was.seen;
    return { ...was, seen, scroll: tree };
  };
  let callOff = (): void => {};
  /** To what comes after this change the scrolled lines of the file before it are of no concern. */
  const settled = (next: (was: Place) => Place): void => {
    change((was) => next(withScrolled(was)));
    callOff();
    scrolled = {};
  };
  onCleanup(() => {
    callOff();
    keepPlace(of, from, withScrolled(now));
  });

  return {
    place,
    /** Where the keys are at first: in the file, or in what stands beside it. */
    isFileFirst: untrack(to) !== undefined,
    dir: createMemo(() => place().dir),
    open,
    front,
    unfolded: createMemo((): ReadonlySet<string> => new Set(folders())),
    /** What is asked of the file at this path, if something is. */
    toOf: (path: string): Goto | undefined => {
      const goto = to();
      return goto?.path === path ? goto : undefined;
    },
    show: (path: string, ask: Ask = {}): void => {
      const { line, keys, isNew, isBack, ...how } = ask;
      setTo(
        keys === undefined
          ? undefined
          : {
              ...{ path, line },
              ...(keys === 'quiet' && { isQuiet: true }),
              ...(isNew && { isNew }),
              ...(isBack && { isBack }),
            },
      );
      // Who asks for its changes once more may be reading its text by now.
      if (how.isChange === true && openIn(now) === path) setTurn((was) => was + 1);
      settled((was) => withTab(shown(was, path, how)));
    },
    /** Its tab stays. */
    keep: (path: string): void => change((was) => kept(was, path)),
    /** `keys`: the file that comes to the front in its place gets them. */
    close: (path: string, keys?: 'file'): void => {
      const next = openIn(closed(now, path));
      if (keys !== undefined && next !== undefined) setTo({ path: next, line: undefined });
      settled((was) => closed(was, path));
    },
    /** On a phone, from the file to what stands beside it. */
    back: (): void => settled((was) => ({ ...was, isOpen: false })),
    unfold: (dirs: readonly string[]): void => change((was) => unfold(was, dirs)),
    fold: (dirs: readonly string[]): void => change((was) => fold(was, dirs)),
    /** This folder on top of the tree; the ones it comes from stay unfolded. */
    lead: (dir: string): void =>
      change((was) => {
        const way: string[] = [];
        for (let each = was.dir; each !== dir && each !== '/'; each = above(each)) way.push(each);
        return { ...unfold(was, way), dir };
      }),
    beside: (side: FilesSide): void => change((was) => ({ ...was, side })),
    typed: (typed: string): void => change((was) => ({ ...was, typed })),
    moved: (was: string, to: string): void => settled((it) => moved(it, was, to)),
    gone: (path: string): void => settled((was) => gone(was, path)),
    scrolls: (what: 'tree' | 'file', to: number): void => {
      scrolled = { ...scrolled, [what]: to };
      callOff();
      callOff = later(() => settled((was) => was), REST_MS);
    },
  };
};

export type FilesState = ReturnType<typeof createFilesState>;
