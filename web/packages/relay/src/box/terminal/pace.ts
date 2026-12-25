// How far a page is behind with drawing a terminal, as the page itself tells it: what waits on the
// way to it, in a proxy or a phone's network, nobody else sees. Too much on its way holds the
// stream. Then megabytes of old output can wait in the SSH channel as well, so when somebody types
// into a flood and does not see what it did, the old output is let go: Ctrl+C has to show.

/** Bytes that may be on their way undrawn. From there on nothing more is read. */
export const WINDOW = 256 * 1024;
/** Less than that is caught up. A page leaves up to 32 KB untold. */
export const NEAR = 64 * 1024;
/** A key whose effect is not on the screen by then waits behind old output. */
export const SLOW_MS = 1500;
/** Behind and silent for so long: its word was lost, or it stopped telling. */
export const SILENT_MS = 20_000;

interface Held {
  pause(): void;
  resume(): void;
}

export interface PaceOptions {
  readonly pipe: Held;
  /** `pause` lets go of the output, `resume` shows the screen as it is. Without it all is kept. */
  readonly screen?: Held;
  /** Calls `fn` after `ms`; gives back what calls it off. */
  readonly later: (fn: () => void, ms: number) => () => void;
}

export interface Pace extends Held {
  /** So many more bytes went to the page. */
  sent(bytes: number): void;
  /** The page has drawn so many, all together. One that never says it is never held for it. */
  seen(bytes: number): void;
  /** Input went to the terminal, */
  asked(): void;
  /** and the stream has come to where it was taken: the oldest one not yet answered. */
  answered(): void;
  end(): void;
}

const nothing = (): void => {};

export const pace = ({ pipe, screen, later }: PaceOptions): Pace => {
  let sent = 0;
  let seen = 0;
  let telling = false;
  /** The page's socket is full. */
  let full = false;
  let held = false;
  let skipping = false;
  let asked = 0;
  let answered = 0;
  /** The input whose effect is waited for, and where in the stream it is once that is known. */
  let input: { readonly number: number; at: number | null } | null = null;
  let stopClock = nothing;
  let stopSilence = nothing;

  const look = (): void => {
    const ahead = telling ? sent - seen : 0;
    if (skipping && ahead < NEAR) {
      skipping = false;
      screen?.resume();
    }
    if (input !== null && input.at !== null && (!telling || input.at - seen < NEAR)) {
      stopClock();
      input = null;
    }
    // While it skips the pipe runs: what is still in it has to go.
    const hold = full || (ahead > WINDOW && !skipping);
    if (hold === held) return;
    held = hold;
    if (hold) pipe.pause();
    else pipe.resume();
  };

  const slow = (): void => {
    input = null;
    // Nothing much on its way to the page: it is the server that takes its time.
    if (screen === undefined || !telling || sent - seen < NEAR) return;
    skipping = true;
    screen.pause();
    look();
  };

  const listen = (): void => {
    stopSilence();
    stopSilence = nothing;
    if (!telling || sent - seen < NEAR) return;
    stopSilence = later(() => {
      telling = false;
      look();
    }, SILENT_MS);
  };

  return {
    sent(bytes) {
      const before = sent - seen;
      sent += bytes;
      if (before < NEAR) listen();
      look();
    },
    seen(bytes) {
      telling = true;
      seen = Math.max(seen, Math.min(bytes, sent));
      listen();
      look();
    },
    asked() {
      asked += 1;
      if (input !== null || skipping || !telling) return;
      input = { number: asked, at: null };
      stopClock = later(slow, SLOW_MS);
    },
    answered() {
      answered += 1;
      if (input?.number !== answered) return;
      input.at = sent;
      look();
    },
    pause() {
      full = true;
      look();
    },
    resume() {
      full = false;
      look();
    },
    end() {
      stopClock();
      stopSilence();
    },
  };
};
