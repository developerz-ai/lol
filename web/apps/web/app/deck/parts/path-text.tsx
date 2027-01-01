// A folder on one line. Too long, it is cut in its middle: the end says which of several it is, and
// that end is always there in full.

import type { JSX } from '@solidjs/web';
import { cutAt } from './format';
import { asShown } from './from-relay';
import styles from './path-text.module.scss';

export function PathText(props: {
  /** `org/repo`, or a path from home. */
  readonly path: string;
}): JSX.Element {
  const path = (): string => asShown(props.path);
  return (
    <span class={styles.path}>
      <span class={styles.start}>{path().slice(0, cutAt(path()))}</span>
      <span class={styles.end}>{path().slice(cutAt(path()))}</span>
    </span>
  );
}
