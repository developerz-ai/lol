// How many wait for a person. Nothing while nobody has to come.

import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import styles from './count.module.scss';
import { useT } from './text';

export function Count(props: { readonly of: number }): JSX.Element {
  const t = useT();
  return (
    <Show when={props.of > 0}>
      <span class={styles.count} title={t('deck.needs.count', { count: props.of })}>
        {props.of}
      </span>
    </Show>
  );
}
