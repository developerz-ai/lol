// The sign of a file in front of its name.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { untrack } from 'solid-js';
import styles from './files.module.scss';
import { kindOf } from './kinds';

export function FileIcon(props: { readonly name: string }): JSX.Element {
  const { sign, tint } = untrack(() => kindOf(props.name));
  // Two letters of it are drawn by the style: they are a picture and no part of the name beside them,
  // for whoever hears it, says it or copies it.
  return (
    <span
      class={[styles.sign, styles[tint]] as string[]}
      data-sign={typeof sign === 'string' ? sign : undefined}
      aria-hidden="true"
    >
      {typeof sign === 'string' ? undefined : <Icon glyph={sign} />}
    </span>
  );
}
