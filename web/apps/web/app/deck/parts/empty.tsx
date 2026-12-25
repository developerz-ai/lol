// Nothing here: which nothing it is, and the next step.
// Ours: the kit's `EmptyState` is a dashed card in the middle, and takes its words as a string only.

import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import styles from './empty.module.scss';

export function Empty(props: {
  readonly title: string;
  readonly children?: JSX.Element | undefined;
  readonly action?: JSX.Element | undefined;
}): JSX.Element {
  return (
    <div class={styles.empty}>
      <p class={styles.title}>{props.title}</p>
      <Show when={props.children}>
        <div class={styles.words}>{props.children}</div>
      </Show>
      <Show when={props.action}>
        <div class={styles.action}>{props.action}</div>
      </Show>
    </div>
  );
}
