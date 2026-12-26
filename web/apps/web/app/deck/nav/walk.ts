// The arrow keys in the sidebar: up and down go from row to row, whatever lies between.

/** A server, a task, a terminal: every link of the list. */
const ROW = 'a[data-row]';

export const walk = (event: KeyboardEvent): void => {
  const step = { ArrowDown: 1, ArrowUp: -1 }[event.key];
  const from = event.currentTarget as HTMLElement;
  if (step === undefined || event.altKey) return;
  const rows = [...(from.closest('nav')?.querySelectorAll<HTMLElement>(ROW) ?? [])];
  const next = rows[rows.indexOf(from) + step];
  if (next === undefined) return;
  event.preventDefault();
  next.focus();
};
