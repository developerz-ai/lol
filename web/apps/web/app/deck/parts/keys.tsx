// A keyboard shortcut as the reader's own keyboard names it: the kit's key, without its edge.

import type { JSX } from '@solidjs/web';
import { Kbd } from '@ultimat3/ui';
import { isApple, keyNames } from './key-names';
import styles from './keys.module.scss';

export const Keys = (props: { readonly combo: string }): JSX.Element => (
  <Kbd class={styles.keys}>{keyNames(props.combo, isApple(navigator.platform))}</Kbd>
);
