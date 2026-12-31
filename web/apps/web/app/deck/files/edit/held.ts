// A file that is open: what the server has, what somebody has typed and not saved, and the way from
// one to the other. A save goes through only when the file is still what was read: an agent may be at
// work in the same folder.
import { MAX_FILE_BYTES, type Problem } from '@web/protocol';
import { createSignal, flush, onCleanup, untrack } from 'solid-js';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import { type Draft, draftOf, keepDraft, saved as savedBefore, saving } from '../drafts';
import { type Ends, readText, withEnds } from '../line-ends';
import { type Known, texts } from '../places';

export interface Held {
  /** Without it there is only what somebody typed. */
  readonly known: () => Known | undefined;
  readonly draft: () => Draft | undefined;
  readonly why: () => Problem | undefined;
  readonly busy: () => boolean;
  readonly isSaved: () => boolean;
  /** Somebody has it as it is by now, or has typed in it: there is something to show. */
  readonly isThere: () => boolean;
  readonly text: () => string;
  /** `null`: it has both, and can only be read. */
  readonly ends: () => Ends | null;
  /** What was typed was typed in another text than the server has now. */
  readonly isBehind: () => boolean;
  /** `instead`: of this draft, which goes once the text of the server is here. */
  readonly read: (instead?: Draft) => Promise<void>;
  /** The same without a word: git says that it was written. */
  readonly follow: () => Promise<void>;
  readonly type: (text: string) => void;
  readonly save: () => void;
  readonly drop: () => void;
  /** Somebody has seen what the server has, and wants theirs. */
  readonly keepMine: () => void;
  /** Something else that was asked of the file did not go through. */
  readonly fail: (error: unknown) => void;
}

export interface Holding {
  readonly box: DeckId;
  readonly path: string;
  /** Runs what brings another text. */
  readonly still: (run: () => void) => void;
  /** With the file that was written: another one, where this is a link. */
  readonly onSaved: (written: string) => void;
  /** It is no text, or too much of it. Answers whether somebody else says what it is. */
  readonly onNoText: () => boolean;
  /** Why it is not saved: no relay takes that much. */
  readonly tooLarge: () => Problem;
}

const NO_TEXT: ReadonlySet<string> = new Set(['not_text', 'too_big']);

export const createHeld = (
  deck: Pick<Deck, 'call'>,
  { box, path, still, onSaved, onNoText, tooLarge }: Holding,
): Held => {
  /** What it was the last time stands there until the server has said what it is. */
  const [known, setKnown] = createSignal<Known | undefined>(texts.of(box, path));
  const [isOld, setIsOld] = createSignal(untrack(known) !== undefined);
  const [draft, setDraft] = createSignal(untrack(() => draftOf(box, path)));
  const [why, setWhy] = createSignal<Problem | undefined>();
  const [busy, setBusy] = createSignal(false);
  const [isSaved, setIsSaved] = createSignal(false);
  /** Closed: what this one asked for is of no concern to the next one, which has its own. */
  let closed = false;
  /** Saves that went through: what was read before one is the text it replaced. */
  let saves = 0;
  /** The reads in the order they were asked for, and the last one that has told something. */
  let reads = 0;
  let heard = 0;
  /** That one, or a save after it, had the text: what is known is what the server has. */
  let isTold = false;
  onCleanup(() => {
    closed = true;
  });

  const learn = (next: Known): void => {
    texts.keep(box, path, next);
    setIsOld(false);
    setKnown(next);
  };
  const keep = (next: Draft | undefined): void => {
    setDraft(next);
    keepDraft(box, path, next);
  };
  const hear = async (isQuiet: boolean, instead?: Draft): Promise<void> => {
    if (!isQuiet) setBusy(true); // one save at a time, also of a window that is closed by now
    await savedBefore(box, path);
    if (closed) return;
    if (!isQuiet) {
      setBusy(false);
      setDraft(draftOf(box, path));
      setWhy(undefined);
      flush();
      // Not where that text is to go.
      if (isNext && instead === undefined) save();
    }
    const before = saves;
    reads += 1;
    const turn = reads;
    try {
      const got = await deck.call(box, 'files.read', { box, path });
      if (closed || saves !== before) return;
      // Answered after a later one it is the older text.
      if (turn > heard) {
        heard = turn;
        isTold = true;
        const now = { ...readText(got.text), stamp: got.stamp };
        const was = untrack(known);
        // The same as before is not drawn anew.
        if (now.stamp === was?.stamp && now.text === was.text) setIsOld(false);
        else still(() => learn(now));
        // It can be read again: what was said of that is over. A save that was refused is not.
        if (isQuiet && untrack(why)?.code !== 'changed') setWhy(undefined);
      }
      // Only for a text that is there in its place: a later answer may have been that the file is gone.
      if (isTold && instead !== undefined && draftOf(box, path) === instead) keep(undefined);
    } catch (error) {
      if (closed || saves !== before || turn < heard) return;
      const problem = problemOf(error);
      if (NO_TEXT.has(problem.code) && untrack(draft) === undefined && onNoText()) return;
      // Nobody has asked, and what is there may well be so: git tells it once more.
      if (isQuiet && problem.code !== 'not_found') return;
      heard = turn;
      isTold = false;
      // What it was before is nothing to read when nobody knows whether it is so.
      if (untrack(isOld) || isQuiet) setKnown(undefined);
      setWhy(problem);
    }
  };

  /** A save was asked for while something else was on its way: it comes after that. */
  let isNext = false;
  const write = async (first: Draft): Promise<void> => {
    let mine: Draft | undefined = first;
    try {
      while (mine !== undefined) {
        isNext = false;
        const from: Draft = mine;
        const whole = withEnds(from.text, from.ends);
        // A relay closes the connection on what is far larger.
        if (new TextEncoder().encode(whole).length > MAX_FILE_BYTES) {
          setWhy(tooLarge());
          return;
        }
        // One after the other: the next one is made from what this one has written.
        const { stamp, path: written = path } = await deck.call(box, 'files.write', {
          ...{ box, path, stamp: from.stamp, text: whole },
        });
        saves += 1;
        isTold = true;
        // Whoever typed on meanwhile has a draft of the file as it is now.
        const now = draftOf(box, path);
        keep(now === undefined || now.text === from.text ? undefined : { ...now, stamp });
        learn({ text: from.text, stamp, ends: from.ends });
        setIsSaved(true);
        onSaved(written);
        mine = isNext ? draftOf(box, path) : undefined;
      }
    } catch (error) {
      setWhy(problemOf(error));
    } finally {
      isNext = false;
      setBusy(false);
    }
  };
  const save = (): void => {
    isNext = busy();
    const mine = draft();
    if (mine === undefined || isNext) return;
    setBusy(true);
    setWhy(undefined);
    void saving(box, path, write(mine));
  };
  return {
    ...{ known, draft, why, busy, isSaved },
    isThere: () => known() !== undefined || draft() !== undefined,
    text: () => draft()?.text ?? known()?.text ?? '',
    ends: () => draft()?.ends ?? known()?.ends ?? null,
    isBehind: () => {
      const [mine, theirs] = [draft(), known()];
      return mine !== undefined && theirs !== undefined && !isOld() && mine.stamp !== theirs.stamp;
    },
    read: (instead) => hear(false, instead),
    follow: () => hear(true),
    type: (text) => {
      // A save is refused when the file is not what this was typed in, so that goes along.
      const from = draft() ?? known();
      if (from === undefined || from.ends === null) return;
      setIsSaved(false);
      // While one is on its way nobody knows what the server will have.
      const isBack = text === known()?.text && !busy();
      keep(isBack ? undefined : { text, stamp: from.stamp, ends: from.ends });
    },
    save,
    drop: () => keep(undefined),
    fail: (error) => void setWhy(problemOf(error)),
    keepMine: () => {
      const [mine, theirs] = [draft(), known()];
      if (mine === undefined || theirs === undefined) return;
      setWhy(undefined);
      keep({ ...mine, stamp: theirs.stamp });
    },
  };
};
