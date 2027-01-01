// The menu of one thing, where the pointer is. Ours: the kit's opens under its own button, and this
// one has no button. It lies over the dialog as a popover, and answers the keys as a menu does.

import type { JSX } from '@solidjs/web';
import { For, flush, onSettled, Show, untrack } from 'solid-js';
import { Keys } from '../../parts/keys';
import type { KeyOf } from '../../parts/keys-of';
import styles from './pop-menu.module.scss';

export interface Entry {
  readonly label: string;
  readonly onSelect: () => void;
  /** The key that does the same on the row itself. */
  readonly keys?: KeyOf | undefined;
  readonly isDanger?: boolean | undefined;
}

export interface Point {
  readonly x: number;
  readonly y: number;
}

export interface PopMenuProps {
  /** What it is of, for the ear. */
  readonly label: string;
  readonly at: Point;
  /** A line between each two. */
  readonly groups: readonly (readonly Entry[])[];
  /** Gone when this returns. `isBack`: the keys go back to where they were. */
  readonly onClose: (isBack: boolean) => void;
}

export function PopMenu(props: PopMenuProps): JSX.Element {
  let menu!: HTMLElement;
  const entries = untrack(() => props.groups.filter((group) => group.length > 0));
  const count = entries.reduce((sum, group) => sum + group.length, 0);
  const rows = (): readonly HTMLElement[] => [...menu.querySelectorAll<HTMLElement>('button')];
  onSettled(() => {
    // Not one that the browser closes by itself: the button of the mouse that has opened it is
    // still down, and comes up outside of it.
    menu.showPopover();
    rows()[0]?.focus();
    const away = (): void => props.onClose(false);
    const press = (event: Event): void => {
      if (!menu.contains(event.target as Node | null)) away();
    };
    document.addEventListener('pointerdown', press, { capture: true });
    window.addEventListener('blur', away);
    window.addEventListener('resize', away);
    return () => {
      document.removeEventListener('pointerdown', press, { capture: true });
      window.removeEventListener('blur', away);
      window.removeEventListener('resize', away);
    };
  });
  const keys = (event: KeyboardEvent): void => {
    const all = rows();
    const at = all.indexOf(document.activeElement as HTMLElement);
    const to = {
      ArrowDown: (at + 1) % all.length,
      ArrowUp: (at - 1 + all.length) % all.length,
      Home: 0,
      End: all.length - 1,
    }[event.key];
    if (to !== undefined) all[to]?.focus();
    else if (event.key === 'Escape' || event.key === 'Tab') props.onClose(true);
    else if (event.key.length === 1 && event.key !== ' ') {
      const letter = event.key.toLowerCase();
      const next = [...all.slice(at + 1), ...all.slice(0, at + 1)];
      next.find((row) => row.textContent.trim().toLowerCase().startsWith(letter))?.focus();
    } else return;
    // Escape is for the menu, and not for the window under it.
    event.preventDefault();
    event.stopPropagation();
  };
  return (
    <div
      ref={(element) => {
        menu = element;
      }}
      class={styles.menu}
      style={{
        '--x': `${untrack(() => props.at.x)}px`,
        '--y': `${untrack(() => props.at.y)}px`,
        '--rows': `${count}`,
        '--lines': `${entries.length - 1}`,
      }}
      popover="manual"
      role="menu"
      tabindex={-1}
      aria-label={props.label}
      onKeyDown={keys}
    >
      <For each={entries}>
        {(group) => (
          // biome-ignore lint/a11y/useSemanticElements: a <fieldset> is of a form, this is of a menu
          <div role="group" class={styles.group}>
            <For each={group}>
              {(entry) => (
                <button
                  type="button"
                  role="menuitem"
                  class={styles.entry}
                  tabindex={-1}
                  // One row is picked, by the keys or by the pointer, and never two.
                  onPointerMove={(event) => event.currentTarget.focus()}
                  data-danger={entry.isDanger === true ? 'true' : undefined}
                  onClick={() => {
                    // Closed first: what opens now gives the keys back to where they were before.
                    props.onClose(true);
                    flush();
                    entry.onSelect();
                  }}
                >
                  <span class={styles.label}>{entry.label}</span>
                  <Show when={entry.keys}>{(keys) => <Keys of={keys()} />}</Show>
                </button>
              )}
            </For>
          </div>
        )}
      </For>
    </div>
  );
}
