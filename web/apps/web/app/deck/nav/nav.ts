// Going places. The browser's history is the state: back closes a sheet or leaves a page, a
// reload stays where it was, and a link opened in a new tab is the same place.
import { createContext, createSignal, useContext } from 'solid-js';
import { linkOf, type Place, placeOf, type Sheet } from './place';

/** The parts of `window` it needs. */
export interface NavHost {
  readonly location: { readonly hash: string };
  readonly history: {
    readonly state: unknown;
    pushState(state: unknown, unused: string, url?: string): void;
    replaceState(state: unknown, unused: string, url?: string): void;
    back(): void;
  };
  addEventListener(type: 'popstate' | 'hashchange', listener: () => void): void;
  removeEventListener(type: 'popstate' | 'hashchange', listener: () => void): void;
}

export interface Nav {
  place(): Place;
  sheet(): Sheet | undefined;
  /**
   * From inside a sheet it takes the sheet's place: back does not open it again. With `replace` it
   * is the page that moves on, and a sheet over it stays.
   */
  go(place: Place, how?: { readonly replace?: boolean }): void;
  /**
   * Opens a sheet over the place, or puts this one where another is. `late`: it took a while to find
   * out, and what was opened since stays; also one whose script is on its way, which `sheet` does
   * not tell yet.
   */
  open(sheet: Sheet, how?: { readonly late?: boolean }): void;
  /**
   * The sheet that is open has done what it was opened for: loaded again it is to be this one.
   * What is on the page stays as it is.
   */
  settle(sheet: Sheet): void;
  /**
   * `stay`: it was answered, and what comes of it takes its step in the history. It is gone when
   * this returns; a step back comes later, and might take along where one is by then.
   */
  close(how?: { readonly stay?: boolean }): void;
  /**
   * To where one came from; the fleet when the link was opened from outside. Places that are
   * `over`, a terminal that ended for one, are passed by.
   */
  back(over?: (place: Place) => boolean): void;
}

interface Entry {
  /** How many of our own places lie before this one. */
  readonly depth: number;
  readonly sheet?: Sheet | undefined;
  /** Had a sheet that was answered: the next place or sheet comes here. */
  readonly spare?: boolean | undefined;
  /**
   * The page went on under a sheet: the address of the step before this one, which cannot be told
   * from here. Good until somebody has been there.
   */
  readonly below?: string | undefined;
}

const entryOf = (state: unknown): Entry => {
  const deck = (state as { deck?: Entry } | null)?.deck;
  return deck ?? { depth: 0 };
};

/** Its step is free for what comes next. */
const takes = ({ sheet, spare }: Entry): boolean => sheet !== undefined || spare === true;

export const createNav = (host: NavHost): Nav & { stop(): void } => {
  const [place, setPlace] = createSignal<Place>(placeOf(host.location.hash), {
    equals: (a, b) => linkOf(a) === linkOf(b),
  });
  const [sheet, setSheet] = createSignal<Sheet | undefined>(entryOf(host.history.state).sheet);

  // Marked as the first of ours, or on the way back it would look like a link that was clicked.
  if (host.history.state === null) host.history.replaceState({ deck: { depth: 0 } }, '');
  /** A sheet was closed, and the browser has yet to take the step back: its step is free, or taken again. */
  let stepping: 'free' | 'taken' | undefined;
  const entryHere = (): Entry => {
    const entry = entryOf(host.history.state);
    // The history still has that sheet, for "Forward". Here it is gone.
    return stepping === 'free' ? { ...entry, sheet: undefined, spare: true } : entry;
  };
  const here = () => ({ ...entryHere(), hash: host.location.hash });
  let at = here();
  let passes: ((place: Place) => boolean) | undefined;

  const read = (): void => {
    const { hash } = host.location;
    // A link that was clicked made an entry of its own, and it does not know what lies before it.
    if (host.history.state === null && hash !== at.hash) {
      host.history.replaceState({ deck: { depth: at.depth + 1 } }, '');
      if (stepping !== undefined) stepping = 'taken';
    }
    const { depth, below } = here();
    if (at.below !== undefined && depth === at.depth - 1) {
      host.history.replaceState(host.history.state, '', at.below);
    } else if (below !== undefined && depth > at.depth) {
      // One comes from there: it has been told, and may have gone on by itself since.
      const entry = entryOf(host.history.state);
      host.history.replaceState({ deck: { ...entry, below: undefined } }, '');
    }
    at = here();
    setPlace(placeOf(at.hash));
    setSheet(at.sheet);
  };
  const moved = (): void => {
    // A link that is clicked meanwhile is not that step: its entry says nothing yet.
    const lands = host.history.state !== null ? stepping : undefined;
    if (lands !== undefined) stepping = undefined;
    if (lands === 'taken') {
      // What took the place of that sheet stays as it is, and gets its step again.
      const { hash, ...entry } = at;
      host.history.pushState({ deck: entry }, '', hash);
    } else read();
    if (passes?.(placeOf(host.location.hash)) === true) goBack();
    else passes = undefined;
  };
  // A link clicked, back, forward. A browser tells one or both.
  host.addEventListener('popstate', moved);
  host.addEventListener('hashchange', read);

  const write = (entry: Entry, replace: boolean, url?: string): void => {
    const { below } = entryOf(host.history.state);
    if (replace) host.history.replaceState({ deck: { below, ...entry } }, '', url);
    else host.history.pushState({ deck: entry }, '', url);
    if (stepping !== undefined) stepping = 'taken';
    read();
  };

  const goBack = (): void => {
    if (entryOf(host.history.state).depth > 0) {
      host.history.back();
      return;
    }
    passes = undefined;
    write({ depth: 0 }, true, linkOf({ at: 'fleet' }));
  };

  return {
    place,
    sheet,
    go: (next, how) => {
      const entry = entryHere();
      const url = linkOf(next);
      if (how?.replace === true) {
        // Not read again: the history gives a copy, and drawn anew it would lose what is typed in it.
        const deck = takes(entry) ? { ...entry, below: url } : entry;
        host.history.replaceState({ deck }, '', url);
        at = here();
        setPlace(placeOf(at.hash));
        return;
      }
      const replace = takes(entry) || url === host.location.hash;
      write({ depth: replace ? entry.depth : entry.depth + 1 }, replace, url);
    },
    open: (next, how) => {
      const entry = entryHere();
      if (how?.late === true && entry.sheet !== undefined) return;
      const over = takes(entry);
      write({ depth: over ? entry.depth : entry.depth + 1, sheet: next }, over);
    },
    settle: (next) => {
      const entry = entryHere();
      if (entry.sheet?.name !== next.name) return;
      host.history.replaceState({ deck: { ...entry, sheet: next } }, '');
      at = here();
    },
    close: (how) => {
      const entry = entryHere();
      if (entry.sheet === undefined) return;
      if (how?.stay === true) {
        write({ depth: entry.depth, spare: true }, true);
        return;
      }
      // Reloaded with a sheet open there may be nothing of ours before it.
      if (entry.depth === 0) {
        write({ depth: 0 }, true);
        return;
      }
      // Gone now: the browser takes the step only later, and what is typed until then is the page's.
      setSheet(undefined);
      const isAsked = stepping !== undefined;
      stepping = 'free';
      if (!isAsked) host.history.back();
    },
    back: (over) => {
      passes = over;
      if (stepping === undefined) goBack();
      // Two at once could lead out of the deck: this one comes after the other.
      else
        passes = () => {
          passes = over;
          return true;
        };
    },
    stop: () => {
      host.removeEventListener('popstate', moved);
      host.removeEventListener('hashchange', read);
    },
  };
};

export const NavContext = createContext<Nav>();

export const useNav = (): Nav => useContext(NavContext);
