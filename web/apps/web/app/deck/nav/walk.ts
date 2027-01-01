// The arrow keys in a sidebar: up and down go from row to row, whatever lies between.

/** A server, a task, a terminal, a changed file: what is pressed in the list. */
const ROW = '[data-row]';

/** `list`: the tag that holds all of the rows. */
export const walk = (event: KeyboardEvent, list: 'nav' | 'ul' = 'nav'): void => {
  const step = { ArrowDown: 1, ArrowUp: -1 }[event.key];
  const from = event.currentTarget as HTMLElement;
  if (event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
  if (step === undefined && event.key !== 'Home' && event.key !== 'End') return;
  const rows = [...(from.closest(list)?.querySelectorAll<HTMLElement>(ROW) ?? [])];
  const next =
    step === undefined ? rows.at(event.key === 'Home' ? 0 : -1) : rows[rows.indexOf(from) + step];
  if (next === undefined) return;
  event.preventDefault();
  next.focus();
};
