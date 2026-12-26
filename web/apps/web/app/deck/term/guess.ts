// Which letters are on their way to a program and will come back as they were typed, so that a line
// around the world does not hold up whoever writes. Nothing here touches the terminal: `ahead.ts`
// draws the answer over it. A letter shows only after the program has echoed others of the same
// line where they were expected, and only in a line that began with something, a prompt. In an
// empty one the terminal itself echoes what is typed ahead of a program that is still at work, and
// that program may ask for a password next.

/** Where the cursor is, and what stands before it in its row. */
export interface Spot {
  /** Counted from the start of the scrollback. */
  readonly row: number;
  readonly before: string;
}

export interface Guess {
  /** What was typed, pasted, or sent by the terminal itself. */
  typed(text: string): void;
  /** Something from the server is on the screen. */
  drawn(): void;
  /** What will stand after the cursor; empty while nobody can say. */
  ahead(): string;
  forget(): void;
}

/** An echo that is back sooner needs no help. */
const SLOW_MS = 80;
/** So many letters of a line came back as typed: this program does echo. */
const SURE = 2;
/** What has not come back while other things have is not going to. */
const STALE_MS = 2000;

const ENTER = '\r';
const BACK = '\x7f';
/** One cell wide, whatever the font. */
const LETTER = /^[\x20-\x7e\u00a1-\u024f]$/;

interface Key {
  readonly text: string;
  readonly at: number;
}

export const guessing = (spot: () => Spot, now: () => number): Guess => {
  /** Typed and not seen yet. After an Enter among them nobody knows where the cursor will be. */
  let keys: readonly Key[] = [];
  /** The cursor as it was last understood. */
  let base: Spot | undefined;
  /** Something stood in the line before its first letter. */
  let hasPrompt = false;
  let echoed = 0;
  let took = 0;

  const forget = (): void => {
    keys = [];
    base = undefined;
    echoed = 0;
  };

  const startAt = (here: Spot): void => {
    base = here;
    echoed = 0;
    hasPrompt = here.before.trim() !== '';
  };
  /** So long a letter is waited for. */
  const patience = (): number => STALE_MS + 2 * took;

  /** What stands after `base` once the first `count` keys have come back. */
  const after = (count: number): string | undefined => {
    let text = '';
    for (const key of keys.slice(0, count)) {
      if (key.text === ENTER || (key.text === BACK && text === '')) return undefined;
      text = key.text === BACK ? text.slice(0, -1) : text + key.text;
    }
    return text;
  };

  return {
    typed(text) {
      // An arrow, a paste, Tab, what a terminal answers: where the cursor goes is the program's.
      if (text !== ENTER && text !== BACK && !LETTER.test(text)) return forget();
      keys = [...keys, { text, at: now() }];
      // It takes away what is there already, not what is on its way.
      if (text === BACK && after(keys.length) === undefined) return forget();
      if (base === undefined) startAt(spot());
    },
    drawn() {
      if (base === undefined) return;
      const here = spot();
      if (here.row === base.row) {
        if (here.before === base.before) return;
        for (let count = 1; count <= keys.length; count += 1) {
          if (here.before !== `${base.before}${after(count)}`) continue;
          took = now() - (keys[count - 1]?.at ?? 0);
          echoed += count;
          keys = keys.slice(count);
          base = here;
          return;
        }
      }
      // Something else was written, or an Enter did its work: what was typed up to it is through.
      const enter = keys.findIndex((key) => key.text === ENTER);
      if (enter === 0 || here.row > base.row) keys = keys.slice(enter + 1);
      const [oldest] = keys;
      if (oldest !== undefined && now() - oldest.at > patience()) keys = [];
      startAt(here);
    },
    ahead() {
      const [oldest] = keys;
      // A program that does nothing with a key says nothing about it either.
      if (oldest !== undefined && now() - oldest.at > patience()) forget();
      return !hasPrompt || echoed < SURE || took < SLOW_MS ? '' : (after(keys.length) ?? '');
    },
    forget,
  };
};
