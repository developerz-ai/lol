import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { Keys } from '../parts/keys';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import styles from './key-sheet.module.scss';

export function KeySheet(props: { readonly onClose: () => void }): JSX.Element {
  const t = useT();
  const rows = [
    { combo: 'mod+k', does: t('deck.switch.open') },
    { combo: 'alt+1…9', does: t('deck.keys.session') },
    { combo: 'h', does: t('deck.keys.home') },
    { combo: 'n', does: t('deck.newTask') },
    { combo: '?', does: t('deck.keys.title') },
  ];
  return (
    <Sheet title={t('deck.keys.title')} onClose={props.onClose}>
      <dl class={styles.keys}>
        <For each={rows}>
          {(row) => (
            <div class={styles.row}>
              <dt>{row.does}</dt>
              <dd class={styles.combo}>
                <Keys combo={row.combo} />
              </dd>
            </div>
          )}
        </For>
      </dl>
    </Sheet>
  );
}
