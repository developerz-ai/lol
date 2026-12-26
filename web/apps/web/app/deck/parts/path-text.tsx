// A folder on one line. Too long, it is cut in its middle: the end says which of several it is, and
// that end is always there in full.

import type { JSX } from '@solidjs/web';
import { cutAt } from './format';
import styles from './path-text.module.scss';

export function PathText(props: {
  /** `org/repo`, or a path from home. */
  readonly path: string;
}): JSX.Element {
  return (
    <span class={styles.path}>
      <span class={styles.start}>{props.path.slice(0, cutAt(props.path))}</span>
      <span class={styles.end}>{props.path.slice(cutAt(props.path))}</span>
    </span>
  );
}
