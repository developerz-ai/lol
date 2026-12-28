// The names of the leaves in a row over the rows, one of which is open. As `parts/tabs.tsx` does it,
// for the viewers that draw without Solid.

import { decimal } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import { tabStep } from '../../../parts/tab-step';
import { make } from '../dom';
import type { Stage } from '../viewer';
import { cut } from './text';

/** Each is a button: ten thousand of them, and the page needs seconds to draw the row. */
export const MOST_LEAVES = 2_000;
const MOST_NAME = 60;
const MOST_TITLE = 1_000;

export interface LeavesInput {
  readonly names: readonly string[];
  /** What the open one is drawn in. */
  readonly panel: HTMLElement;
  /** Begins the names of elements that are this row's alone. */
  readonly id: string;
  readonly t: Stage['t'];
  /** Chosen, or chosen again. */
  readonly choose: (at: number) => void;
}

export interface Leaves {
  readonly el: HTMLElement;
  /** This one is open. */
  mark(at: number): void;
  /** Its tab has the keys. */
  focus(): void;
}

export const leavesOf = ({ names, panel, id, t, choose }: LeavesInput): Leaves => {
  let open = 0;
  const tabs = names.slice(0, MOST_LEAVES).map((name, at) => {
    // One of blanks alone could not be pressed.
    const words = asSeen(cut(name, MOST_NAME)).trim() || String(at + 1);
    const tab = make('button', 'tab', [words]);
    tab.type = 'button';
    tab.id = `${id}-tab-${at}`;
    tab.title = asSeen(cut(name, MOST_TITLE));
    tab.tabIndex = -1;
    tab.setAttribute('role', 'tab');
    tab.setAttribute('aria-selected', 'false');
    tab.setAttribute('aria-controls', panel.id);
    tab.addEventListener('click', () => choose(at));
    tab.addEventListener('keydown', (event) => {
      if (event.ctrlKey || event.metaKey || event.altKey) return;
      const next = tabStep(event.key, open, tabs.length);
      if (next === undefined) return;
      event.preventDefault();
      // The frame would move the chosen cell as well.
      event.stopPropagation();
      choose(next);
      tabs[next]?.focus();
    });
    return tab;
  });
  const list = make('div', 'tabs', tabs);
  list.setAttribute('role', 'tablist');
  list.setAttribute('aria-label', t('look.grid.leaves'));
  const rest = names.length - tabs.length;
  const number = (value: number): string => decimal(t.locale, value, 0);
  const more = t('look.grid.leavesCut', { shown: number(tabs.length), all: number(names.length) });
  panel.setAttribute('role', 'tabpanel');
  return {
    el: make('div', 'leaves', rest > 0 ? [list, make('p', 'note', [more])] : [list]),
    mark: (at) => {
      for (const [index, tab] of tabs.entries()) {
        if (index !== open && index !== at) continue;
        tab.setAttribute('aria-selected', String(index === at));
        tab.tabIndex = index === at ? 0 : -1;
      }
      open = at;
      tabs[at]?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
      panel.setAttribute('aria-labelledby', tabs[at]?.id ?? '');
    },
    focus: () => tabs[open]?.focus(),
  };
};
