// The sign of a file in front of its name.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { untrack } from 'solid-js';
import styles from './files.module.scss';
import { kindOf } from './kinds';

export function FileIcon(props: { readonly name: string }): JSX.Element {
  const { sign, tint } = untrack(() => kindOf(props.name));
  return (
    <span class={[styles.sign, styles[tint]] as string[]} aria-hidden="true">
      {typeof sign === 'string' ? sign : <Icon glyph={sign} />}
    </span>
  );
}
