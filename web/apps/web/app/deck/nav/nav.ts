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
  /** From inside a sheet it takes the sheet's place: back does not open it again. */
  go(place: Place, how?: { readonly replace?: boolean }): void;
  /** Opens a sheet over the place, or puts this one where another is. */
  open(sheet: Sheet): void;
  close(): void;
  /** To where one came from; the fleet when the link was opened from outside. */
  back(): void;
}

interface Entry {
  /** How many of our own places lie before this one. */
  readonly depth: number;
  readonly sheet?: Sheet | undefined;
}

const entryOf = (state: unknown): Entry => {
  const deck = (state as { deck?: Entry } | null)?.deck;
  return deck ?? { depth: 0 };
};

export const createNav = (host: NavHost): Nav & { stop(): void } => {
  const [place, setPlace] = createSignal<Place>(placeOf(host.location.hash), {
    equals: (a, b) => linkOf(a) === linkOf(b),
  });
  const [sheet, setSheet] = createSignal<Sheet | undefined>(entryOf(host.history.state).sheet);

  const read = (): void => {
    setPlace(placeOf(host.location.hash));
    setSheet(entryOf(host.history.state).sheet);
  };
  // A link clicked, back, forward. A browser tells one or both.
  host.addEventListener('popstate', read);
  host.addEventListener('hashchange', read);

  const write = (entry: Entry, replace: boolean, url?: string): void => {
    const state = { deck: entry };
    if (replace) host.history.replaceState(state, '', url);
    else host.history.pushState(state, '', url);
    read();
  };

  return {
    place,
    sheet,
    go: (next, how) => {
      const entry = entryOf(host.history.state);
      const url = linkOf(next);
      const replace =
        how?.replace === true || entry.sheet !== undefined || url === host.location.hash;
      write({ depth: replace ? entry.depth : entry.depth + 1 }, replace, url);
    },
    open: (next) => {
      const entry = entryOf(host.history.state);
      const over = entry.sheet !== undefined;
      write({ depth: over ? entry.depth : entry.depth + 1, sheet: next }, over);
    },
    close: () => {
      const entry = entryOf(host.history.state);
      if (entry.sheet === undefined) return;
      // Reloaded with a sheet open there may be nothing of ours before it.
      if (entry.depth > 0) host.history.back();
      else write({ depth: 0 }, true);
    },
    back: () => {
      if (entryOf(host.history.state).depth > 0) host.history.back();
      else write({ depth: 0 }, true, linkOf({ at: 'fleet' }));
    },
    stop: () => {
      host.removeEventListener('popstate', read);
      host.removeEventListener('hashchange', read);
    },
  };
};

export const NavContext = createContext<Nav>();

export const useNav = (): Nav => useContext(NavContext);
