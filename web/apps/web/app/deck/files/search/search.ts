// The lines that have what somebody looks for. The server is asked when they stop typing, and never
// for two things at once: what was typed meanwhile is asked for when the answer is here.
import type { FoundLine, FoundLines, Problem } from '@web/protocol';
import { type Accessor, createSignal, onCleanup, untrack } from 'solid-js';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';

export interface Sought {
  readonly text: string;
  readonly isCase: boolean;
  readonly isWord: boolean;
  readonly isPattern: boolean;
}

export interface Found extends FoundLines {
  /** What they were asked for. */
  readonly of: Sought;
  /** The folder it was asked for: the names go from there on. */
  readonly dir: string;
}

const NOTHING: Sought = { text: '', isCase: false, isWord: false, isPattern: false };
export const QUIET_MS = 250;

/** What was looked for the last time, by server and folder, as long as this page is here. */
const last = new Map<string, Sought>();

export interface SearchOf {
  readonly deck: Pick<Deck, 'call'>;
  readonly box: DeckId;
  /** The folder on top of the tree. */
  readonly dir: Accessor<string>;
  readonly later: (run: () => void, ms: number) => () => void;
}

export const createSearch = ({ deck, box, dir, later }: SearchOf) => {
  const keyOf = (from: string): string => `${box}\n${from}`;
  const [sought, setSought] = createSignal(untrack(() => last.get(keyOf(dir())) ?? NOTHING));
  /** Beside the signal, which tells what was typed a moment ago only once it is drawn. */
  let now = untrack(sought);
  const [found, setFound] = createSignal<Found>();
  const [why, setWhy] = createSignal<Problem>();
  const [isBusy, setIsBusy] = createSignal(false);
  let callOff = (): void => {};
  let isRunning = false;
  /** It was typed on while the server looked for something else. */
  let isDue = false;
  let isClosed = false;

  const ask = async (): Promise<void> => {
    if (isRunning) {
      isDue = true;
      return;
    }
    const [asked, from] = [now, untrack(dir)];
    isDue = false;
    if (asked.text.trim() === '') return;
    isRunning = true;
    setIsBusy(true);
    /** An answer to what nobody looks for any more replaces nothing. */
    const isWanted = (): boolean => !isClosed && asked === now && from === untrack(dir);
    try {
      const { lines, more } = await deck.call(box, 'files.search', { box, dir: from, ...asked });
      if (isWanted()) {
        setFound({ lines, more, dir: from, of: asked });
        setWhy(undefined);
      }
    } catch (error) {
      if (isWanted()) {
        setFound(undefined);
        setWhy(problemOf(error));
      }
    }
    isRunning = false;
    if (isClosed) return;
    setIsBusy(false);
    if (isDue) await ask();
  };
  const soon = (ms: number): void => {
    callOff();
    callOff = later(() => void ask(), ms);
  };
  const set = (next: Partial<Sought>): void => {
    now = { ...now, ...next };
    last.set(keyOf(untrack(dir)), now);
    setSought(now);
    if (now.text.trim() === '') {
      callOff();
      isDue = false;
      setFound(undefined);
      setWhy(undefined);
    } else {
      // A switch is pressed once; letters come one after the other.
      soon('text' in next ? QUIET_MS : 0);
    }
  };
  onCleanup(() => {
    isClosed = true;
    callOff();
  });
  return {
    sought,
    set,
    /** Once more: the field came back, or another folder is on top of the tree. */
    again: (): void => {
      if (now.text.trim() !== '') soon(0);
    },
    found,
    /** The lines are of what is looked for now, and not of what was before it. */
    isFresh: (): boolean => {
      const lines = untrack(found);
      return lines !== undefined && lines.of === now && lines.dir === untrack(dir);
    },
    why,
    isBusy,
  };
};

export type Search = ReturnType<typeof createSearch>;

export interface Group {
  /** From the folder that was looked in. */
  readonly name: string;
  readonly lines: readonly FoundLine[];
  /** The place of its first line among all of them. */
  readonly from: number;
}

/** The lines of each file together, in the order they came. */
export const grouped = (lines: readonly FoundLine[]): readonly Group[] => {
  const groups: { name: string; lines: FoundLine[]; from: number }[] = [];
  lines.forEach((line, from) => {
    const open = groups.at(-1);
    if (open?.name === line.name) open.lines.push(line);
    else groups.push({ name: line.name, lines: [line], from });
  });
  return groups;
};

/** So much of a line is seen in the side as it is wide at first, and so much stays before a find. */
const IN_SIGHT = 24;
const BEFORE = 12;

/**
 * The line in pieces, those told apart that were found: without the blanks it begins with, and from
 * a little before the first find where that would not be all in sight.
 */
export const pieces = ({ text, at }: FoundLine): readonly (readonly [string, boolean])[] => {
  const blank = text.length - text.trimStart().length;
  const [first, last] = at[0] ?? [blank, blank];
  const out: [string, boolean][] = [];
  let end = Math.min(blank, first);
  if (last - end > IN_SIGHT && first - end > BEFORE) {
    end = first - BEFORE;
    out.push(['…', false]);
  }
  for (const [from, to] of at) {
    if (from < end) continue;
    out.push([text.slice(end, from), false], [text.slice(from, to), true]);
    end = to;
  }
  out.push([text.slice(end), false]);
  return out.filter(([piece]) => piece !== '');
};
