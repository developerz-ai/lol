// A file as it is meant or as it is written, for every kind that is text underneath. The same control
// in both heads, at their end, so that it stays under the hand that has pressed it.

import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { useT } from '../../parts/text';
// The composer's control of two: a sheet of its own would be part of the deck's first load.
import styles from '../../session/composer.module.scss';
import type { LookName } from './looks';

export function Ways(props: {
  readonly isText: boolean;
  readonly onText: (isText: boolean) => void;
}): JSX.Element {
  const t = useT();
  return (
    <fieldset class={styles.as} aria-label={t('deck.files.as')}>
      <For each={[false, true]}>
        {(isText) => (
          <button
            type="button"
            class={styles.way}
            aria-pressed={props.isText === isText ? 'true' : 'false'}
            onClick={() => {
              if (props.isText !== isText) props.onText(isText);
            }}
          >
            {t(isText ? 'deck.files.source' : 'deck.files.rendered')}
          </button>
        )}
      </For>
    </fieldset>
  );
}

const KEY = 'lol.files.source';

/** Where the browser keeps nothing it is kept until the page is loaded again. */
let last = '';
const read = (): readonly string[] => {
  try {
    last = sessionStorage.getItem(KEY) ?? '';
  } catch {
    // Switched off.
  }
  return last.split(' ').filter(Boolean);
};

/** Whether files of this kind were last read as text, in this tab. */
export const isRead = (name: LookName): boolean => read().includes(name);

export const keepRead = (name: LookName, isText: boolean): void => {
  const others = read().filter((each) => each !== name);
  last = [...others, ...(isText ? [name] : [])].join(' ');
  try {
    sessionStorage.setItem(KEY, last);
  } catch {
    // Full or switched off.
  }
};
