// Has the keys until the terminal of this place is there. A field, so that Backspace, a paste and
// every keyboard layout do in it what they do anywhere. Not seen: the terminal draws it all.
import type { JSX } from '@solidjs/web';
import { onSettled, untrack } from 'solid-js';
import { useT } from '../parts/text';
import type { Early } from './early';
import styles from './early-keys.module.scss';

export function EarlyKeys(props: { readonly early: Early; readonly place: string }): JSX.Element {
  const t = useT();
  let field: HTMLTextAreaElement | undefined;
  onSettled(() => {
    // On a phone the keyboard would come up over what one wants to read.
    if (!matchMedia('(pointer: coarse)').matches) field?.focus({ preventScroll: true });
  });
  return (
    <textarea
      ref={(el) => {
        field = el;
      }}
      class={styles.field}
      tabindex={-1}
      aria-label={t('term.opening')}
      autocomplete="off"
      autocapitalize="none"
      spellcheck="false"
      value={untrack(() => props.early.of(props.place))}
      onInput={(event) => props.early.put(props.place, event.currentTarget.value)}
    />
  );
}
