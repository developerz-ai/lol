// What somebody has changed in a file and not saved. It outlives the window: closed with Esc, by
// "Back" or for a look at the terminal, the text is there again when the file is opened. It is kept
// in this tab alone, and as long as there is some, the tab does not load itself anew.
import type { DeckId } from '../store/types';

export interface Draft {
  readonly text: string;
  /** Of the file it was made from: a save over another one is refused. */
  readonly stamp: string;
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
