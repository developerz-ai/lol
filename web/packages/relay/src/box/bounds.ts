// How much one server, and one member, may take of a relay that serves others too. What a server
// sends is its owner's doing or an intruder's, and has no end by itself.
import { refuse } from '../problem';

/** A bucket: so much at once, and so much a second after that. */
export interface Budget {
  /** Takes `amount`; the milliseconds until the bucket is even again, 0 while there is some left. */
  take(amount: number): number;
}

export const makeBudget = (
  atOnce: number,
  aSecond: number,
  now: () => number = () => performance.now(),
): Budget => {
  let left = atOnce;
  let at = now();
  return {
    take: (amount) => {
      const time = now();
      left = Math.min(atOnce, left + ((time - at) / 1000) * aSecond) - amount;
      at = time;
      return left >= 0 ? 0 : Math.ceil((-left / aSecond) * 1000);
    },
  };
};

/** So many at a time; the next ones wait in a row, which has an end too. */
export interface Slots {
  use<T>(work: () => Promise<T>): Promise<T>;
}

export const makeSlots = (atOnce: number, waiting: number): Slots => {
  let used = 0;
  const row: (() => void)[] = [];
  return {
    use: async (work) => {
      if (used >= atOnce) {
        if (row.length >= waiting) {
          throw refuse('busy', 'Too much is asked for at once. Try again in a moment.');
        }
        // The one that leaves hands its place on, so `used` stays as it is.
        await new Promise<void>((resolve) => row.push(resolve));
      } else used += 1;
      try {
        return await work();
      } finally {
        const next = row.shift();
        if (next === undefined) used -= 1;
        else next();
      }
    },
  };
};

const READS_OF_A_BOX = 3;
const READS_OF_A_MEMBER = 6;
/** Waiting costs next to nothing, but a page that asks on and on must hear a no. */
const ROW = 60;
/** Each can hold a line that is not whole yet, and 2 MB that ssh2 takes in while it is paused. */
const FOLLOWS_OF_A_MEMBER = 20;
/** What the sessions of all boxes say about themselves, as text. A long one is some KB. */
const KEPT_OF_A_MEMBER = 16 * 1024 * 1024;

/** What is told of events: what is followed, and pages read back. Whoever has had it waits. */
const EVENTS_OF_A_BOX = { atOnce: 4 * 1024 * 1024, aSecond: 512 * 1024 };
const EVENTS_OF_A_MEMBER = { atOnce: 16 * 1024 * 1024, aSecond: 2 * 1024 * 1024 };

interface Member {
  readonly slots: Slots;
  readonly events: Budget;
  boxes: number;
  follows: number;
  kept: number;
}

const members = new Map<string, Member>();

/** What one box takes of what its member may take with all of them together. */
export interface Share extends Slots {
  /** So many bytes of events came; milliseconds to wait before more of them. */
  readonly events: Budget;
  /** A place for one that is followed: gives it back when called; `null` when there is none. */
  follow(): (() => void) | null;
  /** So many more bytes are kept, or fewer; `false`, and not counted, when that is too much. */
  keep(bytes: number): boolean;
  /** The box is let go, with all it had. */
  leave(): void;
}

export const shareOf = (name: string): Share => {
  const member = members.get(name) ?? {
    slots: makeSlots(READS_OF_A_MEMBER, 4 * ROW),
    events: makeBudget(EVENTS_OF_A_MEMBER.atOnce, EVENTS_OF_A_MEMBER.aSecond),
    ...{ boxes: 0, follows: 0, kept: 0 },
  };
  members.set(name, member);
  member.boxes += 1;
  const own = makeSlots(READS_OF_A_BOX, ROW);
  const events = makeBudget(EVENTS_OF_A_BOX.atOnce, EVENTS_OF_A_BOX.aSecond);
  let [follows, kept, left] = [0, 0, false];
  return {
    use: (work) => own.use(() => member.slots.use(work)),
    events: { take: (bytes) => Math.max(events.take(bytes), member.events.take(bytes)) },
    follow: () => {
      if (left || member.follows >= FOLLOWS_OF_A_MEMBER) return null;
      member.follows += 1;
      follows += 1;
      let given = false;
      return () => {
        if (given || left) return;
        given = true;
        member.follows -= 1;
        follows -= 1;
      };
    },
    keep: (bytes) => {
      if (left || (bytes > 0 && member.kept + bytes > KEPT_OF_A_MEMBER)) return false;
      member.kept += bytes;
      kept += bytes;
      return true;
    },
    leave: () => {
      if (left) return;
      left = true;
      member.boxes -= 1;
      member.follows -= follows;
      member.kept -= kept;
      if (member.boxes === 0) members.delete(name);
    },
  };
};

/** What is kept of each thing a box speaks of: its last word takes the place of the one before. */
export class Tally {
  readonly #sizes = new Map<string, number>();

  constructor(private readonly keep: Share['keep']) {}

  /** `false`, and as it was, when that is too much. */
  set(name: string, bytes: number): boolean {
    if (!this.keep(bytes - (this.#sizes.get(name) ?? 0))) return false;
    this.#sizes.set(name, bytes);
    return true;
  }

  drop(name: string): void {
    this.keep(-(this.#sizes.get(name) ?? 0));
    this.#sizes.delete(name);
  }
}

/** One run for all who ask while it runs. */
export const once = <T>(work: () => Promise<T>): (() => Promise<T>) => {
  let running: Promise<T> | null = null;
  return () => {
    running ??= work().finally(() => {
      running = null;
    });
    return running;
  };
};
