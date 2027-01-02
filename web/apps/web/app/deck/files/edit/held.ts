// A file that is open: what the server has, what somebody has typed and not saved, and the way from
// one to the other. A save goes through only when the file is still what was read: an agent may be at
// work in the same folder.
import {
  EMPTY_STAMP,
  MAX_FILE_BYTES,
  type Output,
  type Problem,
  type TextPart,
} from '@web/protocol';
import { createSignal, flush, onCleanup, untrack } from 'solid-js';
import { SHARE } from '../../git/repos';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import { type Draft, draftOf, keepDraft, saved as savedBefore, saving } from '../drafts';
import { type Ends, readText, writtenAs } from '../line-ends';
import { holds, type Known, texts } from '../places';

/** The line that is to be there, or the end of the file. */
export type Near = number | 'end';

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
  /** `null`: it has both, or is not all here, and can only be read. */
  readonly ends: () => Ends | null;
  /** It is too large to be here as a whole: which part of it this is. */
  readonly part: () => TextPart | undefined;
  /** To another part of such a file. Nothing is asked for a line that is here. */
  readonly seek: (near: Near) => Promise<void>;
  /** What was typed was typed in another text than the server has now. */
  readonly isBehind: () => boolean;
  /** `instead`: of this draft, which goes once the text of the server is here. */
  readonly read: (instead?: Draft) => Promise<void>;
  /** The same without a word: git says that it was written. */
  readonly follow: () => Promise<void>;
  readonly type: (text: string) => void;
  readonly save: () => void;
  /** It is gone: a new file in its place. Never over one that is there again by then. */
  readonly saveAnew: () => void;
  readonly drop: () => void;
  /** Somebody has seen what the server has, and wants theirs. */
  readonly keepMine: () => void;
  /** Something else that was asked of the file did not go through. */
  readonly fail: (why: Problem) => void;
}

export interface Holding {
  readonly box: DeckId;
  readonly path: string;
  /** Of a large file this is to be there at first. */
  readonly near: Near;
  /** Runs what brings another text; `isElsewhere`: from another part of the file, asked for. */
  readonly still: (run: () => void, isElsewhere: boolean) => void;
  /** With the file that was written: another one, where this is a link. */
  readonly onSaved: (written: string) => void;
  /** It is no text, or too much of it. Answers whether somebody else says what it is. */
  readonly onNoText: (why: Problem) => boolean;
  /** Types this over what somebody has typed, where they can: one undo has it back. */
  readonly replace: (text: string) => void;
  /** Why it is not saved: no relay takes that much. */
  readonly tooLarge: () => Problem;
}

const NO_TEXT: ReadonlySet<string> = new Set(['not_text', 'too_big']);

const PLACE = ['line', 'from', 'to', 'size'] as const;
/** The same text stands in many places of a log. */
const isSame = (a: Known, b: Known | undefined): boolean =>
  a.stamp === b?.stamp &&
  a.text === b.text &&
  PLACE.every((each) => a.part?.[each] === b.part?.[each]);

export const createHeld = (
  deck: Pick<Deck, 'call'>,
  { box, path, near: begin, still, onSaved, onNoText, replace, tooLarge }: Holding,
): Held => {
  /** What it was the last time stands there until the server has said what it is. */
  const last = texts.of(box, path);
  // But a part of it may be another one than is asked for now.
  const [known, setKnown] = createSignal<Known | undefined>(last?.part ? undefined : last);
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
  /** What was asked for the last time: it is followed there. */
  let near = begin;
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
  const ask = (instead: Draft | undefined): Promise<Output<'files.read'>> => {
    const mine = draftOf(box, path);
    // What somebody has typed is a whole file: a part says nothing of how the two differ.
    if (mine !== undefined && mine !== instead) return deck.call(box, 'files.read', { box, path });
    // The server counts lines from what is known of it, and not through gigabytes each time.
    const { part, stamp = '' } = texts.of(box, path) ?? {};
    const seen = part && { line: part.line, from: part.from, to: part.to, stamp };
    return deck.call(box, 'files.read', { box, path, near, ...(seen && { seen }) });
  };
  const hear = async (isQuiet: boolean, instead?: Draft, isElsewhere = false): Promise<void> => {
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
      let got = await ask(instead);
      // Somebody has begun to type meanwhile.
      if (got.part !== undefined && !closed && draft() !== instead) got = await ask(instead);
      if (closed || saves !== before) return;
      // Answered after a later one it is the older text.
      if (turn > heard) {
        heard = turn;
        isTold = true;
        const { part, stamp } = got;
        const now: Known = { ...readText(got.text), stamp, ...(part && { part, ends: null }) };
        // The same as before is not drawn anew.
        if (isSame(now, untrack(known))) setIsOld(false);
        else still(() => learn(now), isElsewhere);
        // It can be read again: what was said of that is over. A save that was refused is not.
        if (isQuiet && untrack(why)?.code !== 'changed') setWhy(undefined);
      }
      // Only for a text that is there in its place: a later answer may have been that the file is gone.
      if (isTold && instead !== undefined && draftOf(box, path) === instead) {
        const now = untrack(known);
        if (now !== undefined && now.ends !== null) replace(now.text);
        // One that can only be read has no field to type in.
        keep(undefined);
      }
    } catch (error) {
      if (closed || saves !== before || turn < heard) return;
      const problem = problemOf(error);
      if (NO_TEXT.has(problem.code) && untrack(draft) === undefined && onNoText(problem)) return;
      // Nobody has asked, and what is there may well be so: git tells it once more.
      if (isQuiet && problem.code !== 'not_found') return;
      heard = turn;
      isTold = false;
      // What it was before is nothing to read when nobody knows whether it is so.
      if (untrack(isOld) || isQuiet) setKnown(undefined);
      setWhy(problem);
    }
  };

  let isFollowing = false;
  let isMissed = false;
  const follow = async (): Promise<void> => {
    const now = untrack(known);
    // A small one, or the beginning of any.
    if (near === 1 || (now !== undefined && now.part === undefined)) return hear(true);
    // For another place the server may count through gigabytes, and a log is written on and on. So as
    // git is asked: one at a time, and for a small share of the time.
    isMissed = isFollowing;
    if (isFollowing) return;
    isFollowing = true;
    const began = performance.now();
    await hear(true);
    await new Promise((go) => setTimeout(go, (performance.now() - began) * SHARE));
    isFollowing = false;
    if (isMissed && !closed) await follow();
  };

  /** A relay closes the connection on what is far larger. */
  const isTooLarge = (mine: Draft): boolean =>
    new TextEncoder().encode(writtenAs(mine)).length > MAX_FILE_BYTES;
  /** A save was asked for while something else was on its way: it comes after that. */
  let isNext = false;
  const write = async (first: Draft): Promise<void> => {
    let mine: Draft | undefined = first;
    try {
      while (mine !== undefined) {
        isNext = false;
        const from: Draft = mine;
        if (isTooLarge(from)) {
          setWhy(tooLarge());
          return;
        }
        // One after the other: the next one is made from what this one has written.
        const { stamp, path: written = path } = await deck.call(box, 'files.write', {
          ...{ box, path, stamp: from.stamp, text: writtenAs(from) },
        });
        saves += 1;
        isTold = true;
        // Whoever typed on meanwhile has a draft of the file as it is now.
        const now = draftOf(box, path);
        keep(now === undefined || now.text === from.text ? undefined : { ...now, stamp });
        learn({ ...from, stamp });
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
  const anew = async (mine: Draft): Promise<void> => {
    try {
      await deck.call(box, 'files.make', { box, path, kind: 'file' });
    } catch (error) {
      setBusy(false);
      const problem = problemOf(error);
      // There is one again: it is shown what that has, and they are to choose.
      if (problem.code === 'exists') void hear(false);
      else setWhy(problem);
      return;
    }
    // From here on it is a save like any other, over a file with nothing in it.
    const made = { ...(draftOf(box, path) ?? mine), stamp: EMPTY_STAMP };
    keep(made);
    learn({ ...made, text: '' });
    await write(made);
  };
  const saveAnew = (): void => {
    const mine = draft();
    if (mine === undefined || busy()) return;
    if (isTooLarge(mine)) {
      setWhy(tooLarge());
      return;
    }
    setBusy(true);
    setWhy(undefined);
    void saving(box, path, anew(mine));
  };
  return {
    ...{ known, draft, why, busy, isSaved },
    isThere: () => known() !== undefined || draft() !== undefined,
    text: () => draft()?.text ?? known()?.text ?? '',
    ends: () => draft()?.ends ?? known()?.ends ?? null,
    part: () => (draft() === undefined ? known()?.part : undefined),
    isBehind: () => {
      const [mine, theirs] = [draft(), known()];
      return mine !== undefined && theirs !== undefined && !isOld() && mine.stamp !== theirs.stamp;
    },
    read: (instead) => hear(false, instead),
    follow,
    seek: async (to) => {
      const now = known();
      // It is on its way, or here.
      if (now === undefined && to === near) return;
      if (now !== undefined && (now.part === undefined || (to !== 'end' && holds(now, to)))) return;
      near = to;
      await hear(false, undefined, true);
    },
    type: (text) => {
      // A save is refused when the file is not what this was typed in, so that goes along.
      const from = draft() ?? known();
      if (from === undefined || from.ends === null) return;
      setIsSaved(false);
      // While one is on its way nobody knows what the server will have.
      const isBack = text === known()?.text && !busy();
      const { stamp, ends, isMarked } = from;
      keep(isBack ? undefined : { text, stamp, ends, isMarked });
    },
    ...{ save, saveAnew },
    drop: () => keep(undefined),
    fail: (problem) => void setWhy(problem),
    keepMine: () => {
      const [mine, theirs] = [draft(), known()];
      if (mine === undefined || theirs === undefined) return;
      setWhy(undefined);
      keep({ ...mine, stamp: theirs.stamp });
    },
  };
};
