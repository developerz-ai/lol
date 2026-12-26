// A folder on one line. Too long, it is cut in its middle: the end says which of several it is.

import type { JSX } from '@solidjs/web';
import styles from './path-text.module.scss';

export function PathText(props: {
  /** `org/repo`, or a path from home. */
  readonly path: string;
}): JSX.Element {
  const cut = (): number => Math.max(0, props.path.lastIndexOf('/'));
  return (
    <span class={styles.path}>
      <span class={styles.start}>{props.path.slice(0, cut())}</span>
      <span class={styles.end}>{props.path.slice(cut())}</span>
    </span>
  );
}
