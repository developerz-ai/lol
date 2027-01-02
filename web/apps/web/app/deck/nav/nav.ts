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
  setTimeout(run: () => void, ms: number): unknown;
  addEventListener(type: 'popstate' | 'hashchange', listener: () => void): void;
  removeEventListener(type: 'popstate' | 'hashchange', listener: () => void): void;
}

export interface Nav {
  place(): Place;
  sheet(): Sheet | undefined;
  /** Which page of the history this is: a new one wherever one goes, the same one on the way back. */
  visit(): string | undefined;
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
   * It is gone when this returns, and what comes next takes its step in the history. The browser is
   * not asked for a step back: it takes that later, and with it what came meanwhile.
   */
  close(): void;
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
  /** Had a sheet that was closed: the next place or sheet comes here, and Back passes it by. */
  readonly spare?: boolean | undefined;
  /**
   * The page went on under a sheet: the address of the step before this one, which cannot be told
   * from here. Good until somebody has been there.
   */
  readonly below?: string | undefined;
  readonly visit?: string | undefined;
}

/** Not `randomUUID`, which a page without TLS has not, as on a phone that tries a hub in the making. */
const newVisit = (): string => Math.random().toString(36).slice(2);

const entryOf = (state: unknown): Entry => {
  const deck = (state as { deck?: Entry } | null)?.deck;
  return deck ?? { depth: 0 };
};

/** A step is taken within some 30 ms. One that is not, for the browser keeps only so many, holds nothing up. */
const LANDS_MS = 1000;

const sectionOf = (place: Place): string | undefined =>
  place.at === 'settings' ? place.section : undefined;

/** Its step is free for what comes next. */
const takes = ({ sheet, spare }: Entry): boolean => sheet !== undefined || spare === true;

export const createNav = (host: NavHost): Nav & { stop(): void } => {
  const [place, setPlace] = createSignal<Place>(placeOf(host.location.hash), {
    equals: (a, b) => linkOf(a) === linkOf(b),
  });
  const [sheet, setSheet] = createSignal<Sheet | undefined>(entryOf(host.history.state).sheet);

  // Marked as the first of ours, or on the way back it would look like an address that was typed.
  if (host.history.state === null) {
    host.history.replaceState({ deck: { depth: 0, visit: newVisit() } }, '');
  }
  const here = () => ({ ...entryOf(host.history.state), hash: host.location.hash });
  let at = here();
  const [visit, setVisit] = createSignal<string | undefined>(at.visit);
  /** For the arrow on the page, until it has led somewhere. The browser's own Back has none. */
  let passes: ((place: Place) => boolean) | undefined;
  /** The browser was asked for a step back: until it is there, what comes next would be lost. */
  let stepping = false;
  /** How many it was asked for: the clock of one that has landed says nothing of the next. */
  let steps = 0;
  const waiting: (() => void)[] = [];
  const inTurn = (change: () => void): void => {
    if (stepping) waiting.push(change);
    else change();
  };
  const goOn = (): void => {
    stepping = false;
    while (!stepping && waiting.length > 0) waiting.shift()?.();
  };

  const read = (): void => {
    const { hash } = host.location;
    // An address that was typed made an entry of its own, and it does not know what lies before it.
    if (host.history.state === null) {
      const { hash: was, ...entry } = at;
      const typed = { depth: at.depth + 1, visit: newVisit() };
      host.history.replaceState({ deck: hash === was ? entry : typed }, '');
    }
    const { depth, below } = here();
    if (at.below !== undefined && depth === at.depth - 1) {
      const entry = { ...entryOf(host.history.state), visit: at.visit };
      host.history.replaceState({ deck: entry }, '', at.below);
    } else if (below !== undefined && depth > at.depth) {
      // One comes from there: it has been told, and may have gone on by itself since.
      const entry = entryOf(host.history.state);
      host.history.replaceState({ deck: { ...entry, below: undefined } }, '');
    }
    at = here();
    setPlace(placeOf(at.hash));
    setSheet(at.sheet);
    setVisit(at.visit);
  };
  const moved = (): void => {
    const under = at.spare === true ? at.depth - 1 : undefined;
    read();
    // Under a sheet that was closed lies the page that was seen already.
    if (at.depth === under || passes?.(placeOf(at.hash)) === true) goBack();
    else {
      passes = undefined;
      goOn();
    }
  };
  // An address typed, back, forward. A browser tells one or both.
  host.addEventListener('popstate', moved);
  host.addEventListener('hashchange', read);

  const write = (entry: Entry, replace: boolean, url?: string): void => {
    const { below } = entryOf(host.history.state);
    if (replace) host.history.replaceState({ deck: { below, ...entry } }, '', url);
    else host.history.pushState({ deck: entry }, '', url);
    read();
  };

  /** To the next place, or a sheet over this one: in the step of a sheet, or in one of its own. */
  const step = (next: Pick<Entry, 'sheet'>, url = host.location.hash): void => {
    const over = takes(at);
    const isHere = next.sheet === undefined && url === host.location.hash;
    // Beside each other the sections of the settings are one page: Back leaves them all.
    const isBeside = [at.hash, url].every((each) => sectionOf(placeOf(each)) !== undefined);
    const isSame = next.sheet === undefined && (isHere || isBeside);
    const stays = over || isSame;
    // The step before that of a sheet has the page it lay over, and is no step of its own: Back
    // would show the same page twice.
    const under = over && isSame ? { spare: true, below: url } : { spare: false };
    const visit = next.sheet !== undefined || isHere ? at.visit : newVisit();
    write({ ...next, ...under, visit, depth: stays ? at.depth : at.depth + 1 }, stays, url);
  };

  const goBack = (): void => {
    if (at.depth > 0) {
      stepping = true;
      steps += 1;
      const mine = steps;
      host.setTimeout(() => {
        if (mine !== steps || !stepping) return;
        passes = undefined; // it was for that step alone
        goOn();
      }, LANDS_MS);
      host.history.back();
    } else if (passes === undefined) {
      host.history.back();
    } else {
      passes = undefined;
      write({ depth: 0 }, true, linkOf({ at: 'fleet' }));
      goOn();
    }
  };

  return {
    place,
    sheet,
    visit,
    go: (next, how) => {
      const url = linkOf(next);
      if (how?.replace === true) {
        const entry = { ...entryOf(host.history.state), visit: newVisit() };
        // Not read again: the history gives a copy, and drawn anew it would lose what is typed in it.
        const deck = takes(entry) ? { ...entry, below: url } : entry;
        host.history.replaceState({ deck }, '', url);
        at = here();
        setPlace(placeOf(at.hash));
        setVisit(at.visit);
        return;
      }
      inTurn(() => step({}, url));
    },
    open: (next, how) => {
      if (how?.late === true && (stepping || at.sheet !== undefined)) return;
      inTurn(() => step({ sheet: next }));
    },
    settle: (next) => {
      const entry = entryOf(host.history.state);
      if (entry.sheet?.name !== next.name) return;
      host.history.replaceState({ deck: { ...entry, sheet: next } }, '');
      at = here();
    },
    close: () => {
      const { depth, visit } = at;
      if (at.sheet !== undefined) write({ depth, visit, spare: true }, true);
    },
    back: (over) =>
      inTurn(() => {
        passes = over ?? (() => false);
        goBack();
      }),
    stop: () => {
      waiting.length = 0;
      host.removeEventListener('popstate', moved);
      host.removeEventListener('hashchange', read);
    },
  };
};

export const NavContext = createContext<Nav>();

export const useNav = (): Nav => useContext(NavContext);
