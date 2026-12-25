// The todo list as one reads it: where the work stands first, what is done out of the way.
import type { TodoItem } from '@web/protocol';

/** So many finished ones are still seen at a glance; more are one line. */
const FEW = 5;
/** And so many that come: the rest of a long list would push all else off the screen. */
const NEXT = 8;

export interface TodoView {
  /** Finished or dropped, and too many to stand there. */
  readonly folded: readonly TodoItem[];
  readonly shown: readonly TodoItem[];
  /** Too far off to stand there. */
  readonly later: readonly TodoItem[];
}

const isOver = ({ state }: TodoItem): boolean => state === 'done' || state === 'dropped';

/** The item lol works at; else the first that is open. */
export const currentItem = (items: readonly TodoItem[]): TodoItem | undefined =>
  items.find((item) => item.state === 'in_progress') ??
  items.find((item) => item.state === 'pending');

export const countOf = (
  items: readonly TodoItem[],
): { readonly done: number; readonly total: number } => {
  const kept = items.filter((item) => item.state !== 'dropped');
  return { done: kept.filter((item) => item.state === 'done').length, total: kept.length };
};

/** `runs`: without lol at work no item is the one of now. */
export const viewOf = (items: readonly TodoItem[], runs: boolean): TodoView => {
  const all = runs
    ? items
    : items.map((item) =>
        item.state === 'in_progress' ? { ...item, state: 'pending' as const } : item,
      );
  const over = all.filter(isOver);
  const open = all.filter((item) => !isOver(item));
  const rest = open.length > NEXT + 1 ? NEXT : open.length;
  if (over.length <= FEW) {
    const last = open[rest - 1];
    const end = rest === open.length || last === undefined ? all.length : all.indexOf(last) + 1;
    return { folded: [], shown: all.slice(0, end), later: all.slice(end) };
  }
  const now = open.filter((item) => item.state === 'in_progress');
  const next = [...now, ...open.filter((item) => item.state !== 'in_progress')];
  return { folded: over, shown: next.slice(0, rest), later: next.slice(rest) };
};
