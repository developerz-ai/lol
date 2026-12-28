// Shells whose page was left. For a while each stays attached and keeps its screen, so whoever
// comes back, from a terminal on another server for one, finds it as it is by now: nothing is
// asked of the server, and nothing is drawn from the beginning.
import { createContext, useContext } from 'solid-js';
import type { DeckId } from '../store/types';
import type { LiveTerminal } from './live';

export interface Pool {
  /** The one on this session, if it is still here. From now on it is the caller's. */
  take(session: DeckId): LiveTerminal | undefined;
  put(session: DeckId, terminal: LiveTerminal): void;
  /** Lets go of all of them; answers how many that were. */
  clear(): number;
}

/** A member may have 32 open on a relay, all their pages together. */
export const MOST = 6;
/** What nobody came back to is not read any more. */
export const KEPT_MS = 15 * 60_000;

const nothing = (): void => {};

export const createPool = (later: (fn: () => void, ms: number) => () => void): Pool => {
  /** The one that was left first is first. */
  const all = new Map<DeckId, { readonly terminal: LiveTerminal; readonly callOff: () => void }>();
  const remove = (session: DeckId): LiveTerminal | undefined => {
    const one = all.get(session);
    all.delete(session);
    one?.callOff();
    return one?.terminal;
  };
  const drop = (session: DeckId): void => remove(session)?.dispose();
  return {
    take: remove,
    put(session, terminal) {
      drop(session);
      const { at } = terminal.state();
      // What is over is told where it can be read, and begins anew for the next who opens it.
      if (at === 'ended' || at === 'left') {
        terminal.dispose();
        return;
      }
      terminal.paper.show(false);
      terminal.give({
        became: (state) => {
          if (state.at === 'ended' || state.at === 'left') drop(session);
        },
        // Nobody types here: a program asked its terminal something.
        typed: (text) => terminal.attached.type(text),
        font: nothing,
        copy: nothing,
        visit: nothing,
        paths: { dirs: () => [], find: async () => [], open: nothing },
      });
      all.set(session, { terminal, callOff: later(() => drop(session), KEPT_MS) });
      const [oldest = session] = all.keys();
      if (all.size > MOST) drop(oldest);
    },
    clear() {
      const count = all.size;
      for (const session of [...all.keys()]) drop(session);
      return count;
    },
  };
};

export const PoolContext = createContext<Pool>();

export const usePool = (): Pool => useContext(PoolContext);
