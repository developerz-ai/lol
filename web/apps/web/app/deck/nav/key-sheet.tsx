import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { Keys } from '../parts/keys';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import styles from './key-sheet.module.scss';

export function KeySheet(props: { readonly onClose: () => void }): JSX.Element {
  const t = useT();
  /** The first of two does the same where nobody types; the other works everywhere. */
  const rows = [
    { combos: ['mod+k'], does: t('deck.switch.open') },
    { combos: ['alt+1…9'], does: t('deck.keys.session') },
    { combos: ['n', 'alt+shift+n'], does: t('deck.newTask') },
    { combos: ['t', 'alt+shift+t'], does: t('deck.newTerminal') },
    { combos: ['alt+shift+b'], does: t('deck.keys.side') },
    { combos: ['h'], does: t('deck.nav.home') },
    { combos: ['?'], does: t('deck.keys.title') },
  ];
  const panes = [
    { combos: ['alt+shift+r'], does: t('term.panes.right') },
    { combos: ['alt+shift+d'], does: t('term.panes.down') },
    { combos: ['alt+shift+arrows'], does: t('deck.keys.move') },
    { combos: ['alt+shift+plus', 'alt+shift+minus'], does: t('deck.keys.grow') },
    { combos: ['alt+shift+f'], does: t('deck.files.title') },
    { combos: ['alt+shift+o'], does: t('deck.files.find') },
    { combos: ['alt+shift+g'], does: t('deck.keys.about') },
    { combos: ['alt+shift+x'], does: t('term.tabs.closeAction') },
  ];
  const files = [
    { combos: ['mod+p'], does: t('deck.keys.findFile') },
    { combos: ['mod+f', 'mod+shift+f'], does: t('deck.keys.words') },
    { combos: ['f7', 'shift+f7'], does: t('deck.keys.change') },
    { combos: ['e', 'mod+s'], does: t('deck.keys.edit') },
    { combos: ['f2', 'delete'], does: t('deck.keys.removes') },
    { combos: ['mod+b'], does: t('deck.keys.list') },
    { combos: ['alt+w'], does: t('deck.keys.closeTab') },
  ];
  const List = (list: { readonly rows: typeof rows }): JSX.Element => (
    <dl class={styles.keys}>
      <For each={list.rows}>
        {(row) => (
          <div class={styles.row}>
            <dt>{row.does}</dt>
            <dd class={styles.combo}>
              <For each={row.combos}>{(combo) => <Keys combo={combo} />}</For>
            </dd>
          </div>
        )}
      </For>
    </dl>
  );
  return (
    <Sheet title={t('deck.keys.title')} onClose={props.onClose}>
      <List rows={rows} />
      <h3 class={styles.title}>{t('deck.keys.panes')}</h3>
      <List rows={panes} />
      <h3 class={styles.title}>{t('deck.keys.files')}</h3>
      <List rows={files} />
    </Sheet>
  );
}
