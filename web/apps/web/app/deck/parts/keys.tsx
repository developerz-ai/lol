// A keyboard shortcut as the reader's own keyboard names it: the kit's key, without its edge.

import type { JSX } from '@solidjs/web';
import { Kbd } from '@ultimat3/ui';
import { isApple, keyNames } from './key-names';
import styles from './keys.module.scss';
import { comboOf, type KeyOf } from './keys-of';

/** Of what it does, or one that is spelled out: of the third task, and both of two on the sheet. */
export const Keys = (props: { readonly of: KeyOf } | { readonly combo: string }): JSX.Element => {
  const combo = (): string => ('of' in props ? comboOf(props.of) : props.combo);
  return <Kbd class={styles.keys}>{keyNames(combo(), isApple(navigator.platform))}</Kbd>;
};
