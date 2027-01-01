// Has the keys until the terminal of this place is there. A field, so that Backspace, a paste and
// every keyboard layout do in it what they do anywhere. Not seen: the terminal draws it all.
import type { JSX } from '@solidjs/web';
import { onSettled, untrack } from 'solid-js';
import { useT } from '../parts/text';
import type { Early } from './early';
import styles from './early-keys.module.scss';

export function EarlyKeys(props: {
  readonly early: Early;
  readonly place: string;
  /** As a terminal's: under an open window it gets none, and is given them after it. */
  readonly onKeys?: (focus: () => void) => void;
}): JSX.Element {
  const t = useT();
  let field: HTMLTextAreaElement | undefined;
  onSettled(() => {
    const focus = (): void => field?.focus({ preventScroll: true });
    props.onKeys?.(focus);
    // On a phone the keyboard would come up over what one wants to read.
    if (!matchMedia('(pointer: coarse)').matches) focus();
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
