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
  /** Attempts that run or wait. */
  row: number;
  failures: number[];
}

export interface Gate {
  /** Runs `attempt` when it is its turn. `failed` says how many failures the server has seen in it. */
  pass<T>(address: string, attempt: (failed: (count: number) => void) => Promise<T>): Promise<T>;
  /** Servers something is known of. */
  readonly size: number;
}

export const makeGate = (now: () => number = () => performance.now()): Gate => {
  const doors = new Map<string, Door>();

  const recentOf = (door: Door): number[] => door.failures.filter((at) => now() - at < WINDOW_MS);

  const forget = (): void => {
    for (const [address, door] of doors) {
      if (door.row === 0 && recentOf(door).length === 0) doors.delete(address);
    }
  };

  const refuseWhenHot = (door: Door): void => {
    const recent = recentOf(door);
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
    get size() {
      return doors.size;
    },
    pass: async (address, attempt) => {
      const door = doors.get(address) ?? { last: Promise.resolve(), row: 0, failures: [] };
      doors.set(address, door);
      door.row += 1;
      const turn = door.last.then(() => {
        refuseWhenHot(door);
        return attempt((count) => {
          for (let i = 0; i < count; i += 1) door.failures.push(now());
        });
      });
      door.last = turn.catch(() => undefined);
      try {
        return await turn;
      } finally {
        door.row -= 1;
        forget();
      }
    },
  };
};

/** The one of this relay. */
export const gate = makeGate();
