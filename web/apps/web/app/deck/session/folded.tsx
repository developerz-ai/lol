// Much that is rarely what one looks for, as one line that opens.
import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { createSignal, Show } from 'solid-js';
import styles from './folded.module.scss';

export function Folded(props: {
  readonly glyph: IconGlyph;
  readonly words: string;
  readonly children: JSX.Element;
}): JSX.Element {
  const [open, setOpen] = createSignal(false);
  return (
    <>
      <button
        type="button"
        class={styles.line}
        aria-expanded={open() ? 'true' : 'false'}
        onClick={() => setOpen((was) => !was)}
      >
        <span class={styles.sign}>
          <Icon glyph={props.glyph} />
        </span>
        {props.words}
      </button>
      <Show when={open()}>{props.children}</Show>
    </>
  );
}
