import type { JSX } from '@solidjs/web';
import { For, Show, untrack } from 'solid-js';
import { Keys } from '../parts/keys';
import { KEYS, type KeyOf } from '../parts/keys-of';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import styles from './key-sheet.module.scss';

/** In words what it does, and its keys. Two that belong together share a line. */
type Row = readonly [does: string, ...keys: readonly KeyOf[]];

/** Where one is: the keys for it come first. */
export type KeysAt = 'panes' | 'files';

export function KeySheet(props: {
  readonly at?: KeysAt | undefined;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const rows: readonly Row[] = [
    [t('deck.switch.open'), 'switch'],
    [t('deck.keys.session'), 'sessions'],
    [t('deck.newTask'), 'newTask'],
    [t('deck.newTerminal'), 'newTerminal'],
    [t('deck.keys.side'), 'side'],
    [t('deck.nav.home'), 'home'],
    [t('deck.keys.title'), 'keys'],
  ];
  const panes: readonly Row[] = [
    [t('term.panes.right'), 'splitRight'],
    [t('term.panes.down'), 'splitDown'],
    [t('deck.keys.move'), 'movePane'],
    [t('deck.keys.out'), 'leavePanes'],
    [t('deck.keys.grow'), 'largerPane', 'smallerPane'],
    [t('deck.files.title'), 'files'],
    [t('deck.files.find'), 'fileFromPane'],
    [t('deck.keys.about'), 'about'],
    [t('term.tabs.closeAction'), 'closePane'],
  ];
  const files: readonly Row[] = [
    [t('deck.keys.findFile'), 'goToFile'],
    [t('deck.keys.words'), 'findHere', 'findInFiles'],
    [t('deck.keys.ways'), 'tree', 'changes'],
    [t('deck.keys.change'), 'nextChange', 'previousChange'],
    [t('deck.keys.edit'), 'edit', 'save'],
    [t('deck.keys.ends'), 'fileStart', 'fileEnd'],
    [t('deck.keys.newFile'), 'newFile'],
    [t('deck.keys.removes'), 'rename', 'delete'],
    [t('deck.keys.copyPath'), 'copyPath'],
    [t('deck.keys.list'), 'fileList'],
    [t('deck.keys.closeTab'), 'closeTab'],
    [t('deck.keys.closeWindow'), 'closeWindow'],
  ];
  const parts = {
    everywhere: [t('deck.keys.everywhere'), rows],
    panes: [t('deck.keys.panes'), panes],
    files: [t('deck.keys.files'), files],
  } as const;
  const first = untrack(() => props.at) ?? 'everywhere';
  const order = [first, 'everywhere', 'panes', 'files'] as const;
  const List = (list: { readonly rows: readonly Row[] }): JSX.Element => (
    <dl class={styles.keys}>
      <For each={list.rows}>
        {([does, ...keys]) => (
          <div class={styles.row}>
            <dt>{does}</dt>
            <dd class={styles.combo}>
              <For each={keys.flatMap((of): readonly string[] => KEYS[of])}>
                {(combo) => <Keys combo={combo} />}
              </For>
            </dd>
          </div>
        )}
      </For>
    </dl>
  );
  return (
    <Sheet title={t('deck.keys.title')} focus="[data-first]" onClose={props.onClose}>
      {/* Longer than a small window, with nothing in it to press: the arrows scroll it from here. */}
      <section class={styles.all} tabindex={0} aria-label={t('deck.keys.title')} data-first>
        <For each={[...new Set(order)]}>
          {(name) => (
            <>
              <Show when={name !== 'everywhere' || name !== first}>
                <h3 class={styles.title}>{parts[name][0]}</h3>
              </Show>
              <List rows={parts[name][1]} />
            </>
          )}
        </For>
      </section>
    </Sheet>
  );
}
