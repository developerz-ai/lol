// Who may try to sign in at an address, and when. All members of a relay come from one address, and
// a server that bans an address after a few failures (fail2ban) then locks every one of them out.
// So over all members: one attempt at a time per server, and after three failures in ten minutes
// none until the oldest is ten minutes old.
import { refuse } from '../../problem';

const WINDOW_MS = 10 * 60_000;
const MAX_FAILURES = 3;

interface Door {
  /** The end of the last attempt in the row. */
  last: Promise<unknown>;
  failures: number[];
}

export interface Gate {
  /** Runs `attempt` when it is its turn. `failed` says how many failures the server has seen in it. */
  pass<T>(address: string, attempt: (failed: (count: number) => void) => Promise<T>): Promise<T>;
}

export const makeGate = (now: () => number = () => performance.now()): Gate => {
  const doors = new Map<string, Door>();

  const refuseWhenHot = (door: Door): void => {
    const recent = door.failures.filter((at) => now() - at < WINDOW_MS);
    door.failures = recent;
    const oldest = recent[0];
    if (recent.length < MAX_FAILURES || oldest === undefined) return;
    const minutes = Math.max(1, Math.ceil((oldest + WINDOW_MS - now()) / 60_000));
    throw refuse(
      'too_many_tries',
      `Signing in failed ${recent.length} times in ten minutes. One more could make the server lock this relay out.`,
      `Try again in ${minutes} min.`,
    );
  };

  return {
    pass: async (address, attempt) => {
      const door = doors.get(address) ?? { last: Promise.resolve(), failures: [] };
      doors.set(address, door);
      const turn = door.last.then(() => {
        refuseWhenHot(door);
        return attempt((count) => {
          for (let i = 0; i < count; i += 1) door.failures.push(now());
        });
      });
      door.last = turn.catch(() => undefined);
      return turn;
    },
  };
};

/** The one of this relay. */
export const gate = makeGate();
