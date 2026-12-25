// A `Problem` in words: what is wrong, what to do, and the button that does it.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { Show } from 'solid-js';
import styles from './trouble.module.scss';

export function Trouble(props: {
  readonly problem: Problem;
  /** Inside a row: one line, no box. */
  readonly inline?: boolean | undefined;
  readonly action?: JSX.Element | undefined;
}): JSX.Element {
  return (
    <div
      class={[styles.trouble, { [styles.inline ?? '']: props.inline === true }] as string[]}
      role="alert"
    >
      <div class={styles.words}>
        <span class={styles.message}>{props.problem.message}</span>{' '}
        <Show when={props.problem.fix}>{(fix) => <span class={styles.fix}>{fix()}</span>}</Show>
      </div>
      <Show when={props.action}>
        <div class={styles.action}>{props.action}</div>
      </Show>
    </div>
  );
}
