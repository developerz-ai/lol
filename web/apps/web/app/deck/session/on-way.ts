// A line to lol between the press that sends it and the relay's answer. Whether it arrived nobody
// knows yet, so the kept draft has it until then: in a page that was loaded anew it stands in the
// field again or over it, and nothing sends it by itself, as it may be there already.
import type { DeckId } from '../store/types';

/** With those that were refused, as they were sent: they belong in the field again. */
type Ended = (refused: readonly string[]) => void;

interface Line {
  /** As it went out, `/goal` and all: sent again later it means the same. */
  readonly says: string;
  isRefused: boolean;
}

const lines = new Map<DeckId, readonly Line[]>();
const fields = new Map<DeckId, Ended>();

const linesOf = (id: DeckId): readonly Line[] => lines.get(id) ?? [];

/** The lines of this page to that task, oldest first. */
export const onWay = (id: DeckId): readonly string[] => linesOf(id).map(({ says }) => says);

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

/**
 * `ended` is told when no field is in view. Rejects as `send` does, at once. The line itself is given
 * back when no other to that task waits for its answer: only then the order of all is known.
 */
export const sayOn = async (
  id: DeckId,
  says: string,
  send: () => Promise<void>,
  ended: Ended,
): Promise<void> => {
  const line: Line = { says, isRefused: false };
  lines.set(id, [...linesOf(id), line]);
  try {
    await send();
    lines.set(
      id,
      linesOf(id).filter((each) => each !== line),
    );
  } catch (error) {
    line.isRefused = true;
    throw error;
  } finally {
    const isOver = linesOf(id).every(({ isRefused }) => isRefused);
    const back = isOver ? onWay(id) : [];
    if (isOver) lines.delete(id);
    if (isOver || !line.isRefused) (fields.get(id) ?? ended)(back);
  }
};
