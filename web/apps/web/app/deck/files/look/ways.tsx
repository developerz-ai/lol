// A file as it is meant, as it is written, and as it differs from the last commit: those of the three
// that there are. The same control in each head, at its end, so that it stays under the hand that has
// pressed it.

import type { JSX } from '@solidjs/web';
import { For, Show } from 'solid-js';
import { useT } from '../../parts/text';
// The composer's control of two: a sheet of its own would be part of the deck's first load.
import styles from '../../session/composer.module.scss';
import type { LookName } from './looks';

export type Way = 'drawn' | 'text' | 'changes';

const WORDS = {
  drawn: 'deck.files.rendered',
  text: 'edit.text',
  changes: 'edit.changes',
} as const;

export function Ways(props: {
  readonly way: Way;
  /** With one alone there is nothing to choose. */
  readonly ways: readonly Way[];
  readonly onWay: (way: Way) => void;
}): JSX.Element {
  const t = useT();
  return (
    <Show when={props.ways.length > 1}>
      <fieldset class={styles.as} aria-label={t('deck.files.as')}>
        <For each={props.ways}>
          {(way) => (
            <button
              type="button"
              class={styles.way}
              aria-pressed={props.way === way ? 'true' : 'false'}
              onClick={() => {
                if (props.way !== way) props.onWay(way);
              }}
            >
              {/* Beside what is drawn of it the text is where that comes from. */}
              {way === 'text' && props.ways.includes('drawn')
                ? t('deck.files.source')
                : t(WORDS[way])}
            </button>
          )}
        </For>
      </fieldset>
    </Show>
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
