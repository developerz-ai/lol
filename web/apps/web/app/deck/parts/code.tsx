// Something to paste elsewhere: a command, a key, a code.
// Ours: when the browser refuses the clipboard, the kit's `CopyButton` does nothing and says nothing.
// This one marks the text, so that a hand can copy it.

import type { JSX } from '@solidjs/web';
import { createSignal, onCleanup } from 'solid-js';
import { Button } from './button';
import styles from './code.module.scss';
import { asSeen } from './from-relay';
import { useT } from './text';

/** How long the button says that it worked. */
const SAID_MS = 2000;

export interface CopyCodeProps {
  readonly text: string;
  /** Large and spaced, to be read off and typed: a sign-in code. */
  readonly large?: boolean | undefined;
}

export function CopyCode(props: CopyCodeProps): JSX.Element {
  const t = useT();
  const [state, setState] = createSignal<'ready' | 'copied' | 'refused'>('ready');
  const shown = (): string => asSeen(props.text);
  let code: HTMLElement | undefined;
  let timer: ReturnType<typeof setTimeout> | undefined;
  onCleanup(() => clearTimeout(timer));

  const copy = async (): Promise<void> => {
    try {
      await navigator.clipboard.writeText(shown());
      setState('copied');
    } catch {
      // No permission, or no https: the text is selected, Ctrl+C is one key away.
      if (code !== undefined) getSelection()?.selectAllChildren(code);
      setState('refused');
    }
    clearTimeout(timer);
    timer = setTimeout(() => setState('ready'), SAID_MS);
  };
  const says = (): string => {
    if (state() === 'copied') return t('deck.copied');
    return state() === 'refused' ? t('deck.selected') : t('deck.copy');
  };
  return (
    <div class={[styles.code, { [styles.large ?? '']: props.large === true }] as string[]}>
      <code
        ref={(el) => {
          code = el;
        }}
        class={styles.text}
      >
        {shown()}
      </code>
      <span class={styles.action} aria-live="polite">
        <Button small onClick={() => void copy()}>
          {says()}
        </Button>
      </span>
    </div>
  );
}
