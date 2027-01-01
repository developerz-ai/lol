// The sidebar over the page, where there is no room for one beside it: a phone goes from any task or
// terminal to any other in two presses, and no keyboard comes up over the list.

import type { JSX } from '@solidjs/web';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useNav } from './nav';
import styles from './side-sheet.module.scss';
import { KeysButton, SideList } from './sidebar';

export function SideSheet(props: { readonly onClose: () => void }): JSX.Element {
  const t = useT();
  const nav = useNav();
  return (
    <Sheet title={t('deck.nav.label')} onClose={props.onClose}>
      <div class={styles.top}>
        <button type="button" class={styles.find} onClick={() => nav.open({ name: 'switch' })}>
          {t('deck.switch.placeholder')}
        </button>
        <KeysButton />
      </div>
      <SideList over />
    </Sheet>
  );
}
