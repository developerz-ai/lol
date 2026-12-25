// Views of one thing. Arrow keys walk them, as a tab list promises.
// Ours: the kit's `Tabs` holds the panels too and makes all of them anew when a tab is added, which
// would end the terminals that run in them. Here the panels are whoever's they were.

import type { JSX } from '@solidjs/web';
import { createEffect, For } from 'solid-js';
import { tabStep } from './tab-step';
import styles from './tabs.module.scss';

export interface TabItem<V extends string> {
  readonly value: V;
  readonly label: string;
}

export interface TabsProps<V extends string> {
  /** What they are views of, for the ear. */
  readonly label: string;
  readonly value: V;
  readonly items: readonly TabItem<V>[];
  readonly onChange: (value: V) => void;
}

export function Tabs<V extends string>(props: TabsProps<V>): JSX.Element {
  let list: HTMLDivElement | undefined;
  // A new one is the last, and on a phone that is beyond the edge.
  createEffect(
    () => props.items.findIndex((item) => item.value === props.value),
    (at) => {
      list?.children[at]?.scrollIntoView?.({ block: 'nearest', inline: 'nearest' });
    },
  );
  const step = (event: KeyboardEvent): void => {
    const at = props.items.findIndex((item) => item.value === props.value);
    const next = tabStep(event.key, at, props.items.length);
    const item = next === undefined ? undefined : props.items[next];
    if (next === undefined || item === undefined) return;
    event.preventDefault();
    props.onChange(item.value);
    (list?.children[next] as HTMLElement | undefined)?.focus();
  };
  return (
    <div
      ref={(el) => {
        list = el;
      }}
      class={styles.tabs}
      role="tablist"
      aria-label={props.label}
    >
      <For each={props.items} keyed={(item) => item.value}>
        {(item) => (
          <button
            type="button"
            role="tab"
            class={styles.tab}
            aria-selected={item().value === props.value ? 'true' : 'false'}
            tabindex={item().value === props.value ? 0 : -1}
            onClick={() => props.onChange(item().value)}
            onKeyDown={step}
          >
            {item().label}
          </button>
        )}
      </For>
    </div>
  );
}
