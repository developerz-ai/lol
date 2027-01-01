// The search in a file that is open: what is looked for, where it is, and which one is in front.
import { createMemo, createSignal, flush, untrack } from 'solid-js';
import { hitFrom, hitsOf } from './find';

export interface Finding {
  readonly isOpen: () => boolean;
  readonly words: () => string;
  readonly isCase: () => boolean;
  /** Where each begins. None while it is closed. */
  readonly hits: () => readonly number[];
  /** Of these the one in front, by its place among them. */
  readonly front: () => number | undefined;
  /** `from`: where somebody is in the text; without words it goes on with the last ones. */
  readonly open: (from: number, words?: string) => void;
  readonly close: () => void;
  readonly look: (words: string) => void;
  readonly turnCase: () => void;
  /** To the next one, or the one before, round and round. */
  readonly step: (way: 1 | -1) => void;
}

/** `onFront`: this one is to be in sight. */
export const createFinding = (
  text: () => string,
  onFront: (from: number, to: number) => void,
): Finding => {
  const [isOpen, setIsOpen] = createSignal(false);
  const [words, setWords] = createSignal('');
  const [isCase, setIsCase] = createSignal(false);
  /** The one in front begins there, or somebody was there when the search began. */
  const [at, setAt] = createSignal(0);
  const hits = createMemo(() => (isOpen() ? hitsOf(text(), words(), isCase()) : []));
  const front = createMemo(() => hitFrom(hits(), at()));
  const show = (): void => {
    flush();
    const hit = untrack(() => hits()[front() ?? -1]);
    if (hit !== undefined) onFront(hit, hit + untrack(words).length);
  };
  return {
    ...{ isOpen, words, isCase, hits, front },
    open: (from, next) => {
      setIsOpen(true);
      setAt(from);
      if (next !== undefined) setWords(next);
      show();
    },
    close: () => {
      setIsOpen(false);
      flush();
    },
    // From where it began: with each letter more it is the first one there that still fits.
    look: (next) => {
      setWords(next);
      show();
    },
    turnCase: () => {
      setIsCase((was) => !was);
      show();
    },
    step: (way) => {
      const all = untrack(hits);
      const now = untrack(front);
      if (now === undefined) return;
      setAt(all[(now + way + all.length) % all.length] ?? 0);
      show();
    },
  };
};
