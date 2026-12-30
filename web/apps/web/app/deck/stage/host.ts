// A browser's address and history in memory, for `createNav`.
import type { NavHost } from '../nav/nav';

export const memoryHost = (hash: string): NavHost => {
  const entries: { state: unknown; hash: string }[] = [{ state: null, hash }];
  let at = 0;
  const listeners = new Set<() => void>();
  const current = (): { state: unknown; hash: string } => entries[at] ?? { state: null, hash };
  return {
    setTimeout: (run, ms) => setTimeout(run, ms),
    location: {
      get hash() {
        return current().hash;
      },
    },
    history: {
      get state() {
        return current().state;
      },
      pushState: (state, _, url) => {
        entries.splice(at + 1, entries.length, { state, hash: url ?? current().hash });
        at += 1;
      },
      replaceState: (state, _, url) => {
        entries[at] = { state, hash: url ?? current().hash };
      },
      back: () => {
        at = Math.max(0, at - 1);
        for (const run of listeners) run();
      },
    },
    addEventListener: (_, listener) => listeners.add(listener),
    removeEventListener: (_, listener) => listeners.delete(listener),
  };
};
