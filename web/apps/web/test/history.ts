// The deck's navigation over a history in memory. The navigation is handed in: its test loads it
// over the browser's Solid, and what this file imported would be there before.
import type { createNav as CreateNav, NavHost } from '../app/deck/nav/nav';

/**
 * A window's history, as much of it as the deck uses. A step that is asked for is taken at once, or
 * `late`: when `land` says so, as in a browser. Which one that is by then, if the page went on
 * meanwhile, is not the same everywhere: counted from where it was asked, or from where one is.
 */
export const aWindow = (hash = '', late?: 'from there' | 'from here') => {
  const entries: { state: unknown; hash: string }[] = [{ state: null, hash }];
  let at = 0;
  let out = false;
  const heard = new Set<() => void>();
  const now = () => entries[at] ?? { state: null, hash: '' };
  const asked: { readonly by: number; readonly to: number }[] = [];
  const land = (): void => {
    for (let step = asked.shift(); step !== undefined; step = asked.shift()) {
      const to = late === 'from here' ? at + step.by : step.to;
      if (to < 0) out = true;
      if (entries[to] === undefined) continue;
      at = to;
      for (const each of heard) each();
    }
  };
  const step = (by: number): void => {
    asked.push({ by, to: (asked.at(-1)?.to ?? at) + by });
    if (late === undefined) land();
  };
  const timers: (() => void)[] = [];
  const host: NavHost = {
    setTimeout: (run) => timers.push(run),
    location: {
      get hash() {
        return now().hash;
      },
    },
    history: {
      get state() {
        return now().state;
      },
      pushState: (state, _, url) => {
        entries.splice(at + 1, entries.length, { state, hash: url ?? now().hash });
        at += 1;
      },
      replaceState: (state, _, url) => {
        entries[at] = { state, hash: url ?? now().hash };
      },
      back: () => step(-1),
    },
    addEventListener: (_, listener) => void heard.add(listener),
    removeEventListener: (_, listener) => void heard.delete(listener),
  };
  /** Into the address bar: the browser makes the entry, and says so afterwards. */
  const type = (hash: string): void => {
    // To where one is: the same entry.
    if (hash !== now().hash) {
      entries.splice(at + 1, entries.length, { state: null, hash });
      at += 1;
    }
    for (const each of heard) each();
  };
  /** Out of the deck, to the page before it. */
  const isOut = () => out;
  /** The clock goes on: all that waits for it has its turn, or only the first so many. */
  const later = (count = timers.length): void => {
    for (const run of timers.splice(0, count)) run();
  };
  return {
    later,
    host,
    entries: () => entries.length,
    heard,
    type,
    forward: () => step(1),
    land,
    isOut,
  };
};

export const navOver = (createNav: typeof CreateNav, flush: () => void) => {
  const stops: (() => void)[] = [];
  const open = (hash?: string, late?: Parameters<typeof aWindow>[1]) => {
    const page = aWindow(hash, late);
    const nav = createNav(page.host);
    stops.push(() => nav.stop());
    /** The address, and the sheet that is open. */
    const seen = () => {
      flush();
      return [page.host.location.hash, nav.sheet()?.name];
    };
    return { ...page, nav, seen };
  };
  /** After each test. */
  const stopAll = (): void => {
    for (const stop of stops.splice(0)) stop();
  };
  return { open, stops, stopAll };
};
