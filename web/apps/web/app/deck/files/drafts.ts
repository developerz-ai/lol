// What somebody has changed in a file and not saved. It outlives the window: closed with Esc, by
// "Back" or for a look at the terminal, the text is there again when the file is opened. It is kept
// in this tab alone, and as long as there is some, the tab does not load itself anew.
import type { DeckId } from '../store/types';
import type { Ends } from './line-ends';

export interface Draft {
  readonly text: string;
  /** Of the file it was made from: a save over another one is refused. */
  readonly stamp: string;
  readonly ends: Ends;
}

const drafts = new Map<string, Draft>();
const keyOf = (box: DeckId, path: string): string => `${box}\n${path}`;

export const draftOf = (box: DeckId, path: string): Draft | undefined =>
  drafts.get(keyOf(box, path));

/** `undefined`: saved, or as it is on the server. */
export const keepDraft = (box: DeckId, path: string, draft: Draft | undefined): void => {
  if (draft === undefined) drafts.delete(keyOf(box, path));
  else drafts.set(keyOf(box, path), draft);
};

export const hasDrafts = (): boolean => drafts.size > 0;

/** The files of that server which somebody has typed in and not saved. */
export const unsavedOn = (box: DeckId): readonly string[] =>
  [...drafts.keys()]
    .filter((key) => key.startsWith(`${box}\n`))
    .map((key) => key.slice(box.length + 1));

const saves = new Map<string, Promise<void>>();

/** Whoever opens the file meanwhile waits for it (`saved`), and then reads what it has made. */
export const saving = (box: DeckId, path: string, work: Promise<void>): Promise<void> => {
  const key = keyOf(box, path);
  const done = work.finally(() => {
    if (saves.get(key) === done) saves.delete(key);
  });
  saves.set(key, done);
  return done;
};
export const saved = async (box: DeckId, path: string): Promise<void> =>
  saves.get(keyOf(box, path));
