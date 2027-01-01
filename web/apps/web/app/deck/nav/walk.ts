// The arrow keys in a sidebar: up and down go from row to row, whatever lies between.

/** A server, a task, a terminal, a changed file: what is pressed in the list. */
const ROW = '[data-row]';

/** To what is in view in the sidebar; answers whether there is one. */
export const toSidebar = (): boolean => {
  const side = document.querySelector<HTMLElement>('[data-sidebar]');
  // A narrow window has it as a sheet, and here only its place.
  if (side === null || side.checkVisibility?.() === false) return false;
  const here = ['[data-row][aria-current]', '[aria-current]', 'a'];
  const row = here.map((each) => side.querySelector<HTMLElement>(each)).find((one) => one !== null);
  row?.focus();
  return true;
};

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
