// In the place of a file while none is open: what one can do from here, by its key. No buttons, all of
// it is beside it already; on a screen without keys a word is enough.

import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { Keys } from '../parts/keys';
import type { KeyOf } from '../parts/keys-of';
import { useT } from '../parts/text';
import styles from './files.module.scss';

export function NothingOpen(): JSX.Element {
  const t = useT();
  const rows: readonly (readonly [string, KeyOf])[] = [
    [t('deck.files.find'), 'goToFile'],
    [t('tree.search.label'), 'findInFiles'],
    [t('tree.newFile'), 'newFile'],
    [t('tree.way.changes'), 'changes'],
    [t('deck.close'), 'closeWindow'],
  ];
  return (
    <div class={styles.nothing}>
      <p class={styles.pick}>{t('tree.pick')}</p>
      <dl class={styles.can}>
        <For each={rows}>
          {([does, of]) => (
            <div>
              <dt>{does}</dt>
              <dd>
                <Keys of={of} />
              </dd>
            </div>
          )}
        </For>
      </dl>
    </div>
  );
}
