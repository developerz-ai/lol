// What somebody has changed in a file and not saved. It outlives the window: closed with Esc, by
// "Back" or for a look at the terminal, the text is there again when the file is opened. It is kept
// in this tab alone, and as long as there is some, the tab does not load itself anew.
import { createSignal } from 'solid-js';
import type { DeckId } from '../store/types';
import type { Ends } from './line-ends';

export interface Draft {
  readonly text: string;
  /** Of the file it was made from: a save over another one is refused. */
  readonly stamp: string;
  readonly ends: Ends;
}

const drafts = new Map<string, Draft>();
/** Changes when a file gets a draft or loses it, not with each letter. */
const [files, setFiles] = createSignal<readonly string[]>([]);
/** The browser asks before the page is left: then they would be gone. */
const ask = (event: Event): void => event.preventDefault();
const keyOf = (box: DeckId, path: string): string => `${box}\n${path}`;

export const draftOf = (box: DeckId, path: string): Draft | undefined =>
  drafts.get(keyOf(box, path));

/** `undefined`: saved, or as it is on the server. */
export const keepDraft = (box: DeckId, path: string, draft: Draft | undefined): void => {
  const key = keyOf(box, path);
  const isNews = drafts.has(key) !== (draft !== undefined);
  if (draft === undefined) drafts.delete(key);
  else drafts.set(key, draft);
  if (!isNews) return;
  setFiles([...drafts.keys()]);
  // Not always: a page that hears it is not kept for the way back to it.
  if (drafts.size > 0) addEventListener('beforeunload', ask);
  else removeEventListener('beforeunload', ask);
};

export const hasDrafts = (): boolean => drafts.size > 0;

/** The files of that server which somebody has typed in and not saved; whoever shows them is told. */
export const unsavedOn = (box: DeckId): readonly string[] =>
  files()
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
