// All servers and what lol does on each, for a look of two seconds. On top, in words, what waits
// for a person; below, every server in its place.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { For, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { PageHeader } from '../parts/header';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { BoxBlock } from './box-block';
import styles from './fleet.module.scss';
import { Needs } from './needs';

export function Fleet(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  return (
    <>
      <PageHeader
        noBack
        title={t('deck.fleet.title')}
        actions={
          <Button kind="quiet" icon={iconPlus} onClick={() => nav.open({ name: 'add-box' })}>
            {t('deck.addServer')}
          </Button>
        }
      />
      <div class={styles.page}>
        <Show when={deck.needs().length > 0}>
          <Needs />
        </Show>
        <Show
          when={deck.boxIds().length > 0}
          fallback={<p class={styles.first}>{t('deck.fleet.connecting')}</p>}
        >
          <ul class={styles.boxes}>
            <For each={deck.boxIds()}>{(id) => <BoxBlock id={id} />}</For>
          </ul>
        </Show>
      </div>
    </>
  );
}
