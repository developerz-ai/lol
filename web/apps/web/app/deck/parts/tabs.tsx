// Views of one thing. Arrow keys walk them, as a tab list promises, and Down leads into one.
// Ours: the kit's `Tabs` holds the panels too and makes all of them anew when a tab is added, which
// would end the terminals that run in them. Here the panels are whoever's they were.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconX } from '@ultimat3/ui/icons/x';
import { createEffect, createUniqueId, For, Show } from 'solid-js';
import { tabStep } from './tab-step';
import styles from './tabs.module.scss';

export interface TabItem<V extends string> {
  readonly value: V;
  readonly label: string;
  /** It can be closed: what its cross says. */
  readonly close?: string;
}

export interface TabsProps<V extends string> {
  /** What they are views of, for the ear. */
  readonly label: string;
  readonly value: V;
  readonly items: readonly TabItem<V>[];
  /** By a press, Enter or Down: for who goes on in it. */
  readonly onChange: (value: V) => void;
  /** By an arrow, which may go on to the next one. */
  readonly onWalk: (value: V) => void;
  /** By its cross, the middle button or Delete. */
  readonly onClose?: (value: V) => void;
}

export function Tabs<V extends string>(props: TabsProps<V>): JSX.Element {
  const id = createUniqueId();
  let list: HTMLDivElement | undefined;
  const cells = (): readonly HTMLElement[] =>
    list === undefined ? [] : [...list.querySelectorAll<HTMLElement>('[role="tab"]')];
  // A new one is the last, and on a phone that is beyond the edge.
  createEffect(
    () => props.items.findIndex((item) => item.value === props.value),
    (at) => {
      const cell = cells()[at]?.parentNode as Element | undefined;
      if (list === undefined || cell === undefined) return;
      // Not `scrollIntoView`: in a low window the tabs scroll away with the page, which that would
      // bring back to them from where somebody reads.
      const [seen, its] = [list.getBoundingClientRect(), cell.getBoundingClientRect()];
      const beyond = Math.min(0, its.left - seen.left) + Math.max(0, its.right - seen.right);
      if (beyond !== 0) list.scrollLeft += beyond;
    },
  );
  const step = (event: KeyboardEvent): void => {
    const at = props.items.findIndex((item) => item.value === props.value);
    const next = tabStep(event.key, at, props.items.length);
    const item = next === undefined ? undefined : props.items[next];
    if (next === undefined || item === undefined) return;
    event.preventDefault();
    props.onWalk(item.value);
    cells()[next]?.focus();
  };
  const close = (item: TabItem<V>): void => {
    if (item.close !== undefined) props.onClose?.(item.value);
  };
  return (
    <div
      ref={(el) => {
        list = el;
      }}
      class={styles.tabs}
    >
      {/* Its tabs, and not their crosses: a list of tabs holds nothing else for who hears it. */}
      <span
        class={styles.list}
        role="tablist"
        aria-label={props.label}
        aria-owns={props.items.map((_, at) => `${id}-${at}`).join(' ')}
      />
      <For each={props.items} keyed={(item) => item.value}>
        {(item, at) => (
          <span class={styles.cell}>
            <button
              type="button"
              role="tab"
              id={`${id}-${at()}`}
              class={styles.tab}
              aria-selected={item().value === props.value ? 'true' : 'false'}
              tabindex={item().value === props.value ? 0 : -1}
              onClick={() => props.onChange(item().value)}
              onAuxClick={(event) => {
                if (event.button === 1) close(item());
              }}
              onKeyDown={(event) => {
                if (event.key === 'Delete') close(item());
                else if (event.key === 'ArrowDown') {
                  event.preventDefault();
                  props.onChange(item().value);
                } else step(event);
              }}
            >
              {item().label}
            </button>
            <Show when={item().close}>
              {(label) => (
                // A keyboard walks the tabs alone, and has Delete on each.
                <button
                  type="button"
                  class={styles.close}
                  title={label()}
                  aria-label={label()}
                  tabindex={-1}
                  onClick={() => close(item())}
                >
                  <Icon glyph={iconX} />
                </button>
              )}
            </Show>
          </span>
        )}
      </For>
    </div>
  );
}
