// A line to lol between the press that sends it and the relay's answer. Whether it arrived nobody
// knows yet, so the kept draft has it until then: in a page that was loaded anew it stands in the
// field again or over it, and nothing sends it by itself, as it may be there already.
import type { DeckId } from '../store/types';

/** With the line when it was refused: it belongs in the field again. */
type Ended = (refused: string | undefined) => void;

const lines = new Map<DeckId, readonly string[]>();
const fields = new Map<DeckId, Ended>();

/** The lines of this page to that task, oldest first. */
export const onWay = (id: DeckId): readonly string[] => lines.get(id) ?? [];

/** Loaded anew now, the page could not say whether they arrived. */
export const isSaying = (): boolean => lines.size > 0;

/**
 * The field of that task is in view: it hears of every line, also of one sent before one went away
 * and came back. Returns how to stop.
 */
export const fieldOf = (id: DeckId, ended: Ended): (() => void) => {
  fields.set(id, ended);
  return () => {
    if (fields.get(id) === ended) fields.delete(id);
  };
};

/** `ended` is told when no field is in view. Rejects as `send` does. */
export const sayOn = async (
  id: DeckId,
  text: string,
  send: () => Promise<void>,
  ended: Ended,
): Promise<void> => {
  lines.set(id, [...onWay(id), text]);
  let refused: string | undefined = text;
  try {
    await send();
    refused = undefined;
  } finally {
    const left = onWay(id).toSpliced(onWay(id).indexOf(text), 1);
    if (left.length > 0) lines.set(id, left);
    else lines.delete(id);
    (fields.get(id) ?? ended)(refused);
  }
};
