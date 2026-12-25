// A phone's way around, under the thumb.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconArrowRightLeft } from '@ultimat3/ui/icons/arrow-right-left';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconServer } from '@ultimat3/ui/icons/server';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { Show } from 'solid-js';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import styles from './bottom-bar.module.scss';
import { useNav } from './nav';
import { useOpener } from './new-terminal';
import { linkOf } from './place';
import { startHere } from './start-here';

export function BottomBar(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  return (
    <nav class={styles.bar} aria-label={t('deck.nav.label')}>
      <a
        class={styles.item}
        href={linkOf({ at: 'fleet' })}
        aria-current={nav.place().at === 'fleet' ? 'page' : undefined}
      >
        <span class={styles.icon}>
          <Icon glyph={iconServer} />
          <Show when={deck.needs().length > 0}>
            <span class={styles.count}>{deck.needs().length}</span>
          </Show>
        </span>
        {t('deck.fleet.title')}
      </a>
      <button type="button" class={styles.item} onClick={() => nav.open({ name: 'switch' })}>
        <span class={styles.icon}>
          <Icon glyph={iconArrowRightLeft} />
        </span>
        {t('deck.switch.short')}
      </button>
      <button
        type="button"
        class={styles.item}
        onClick={() => nav.open(startHere(deck, nav.place()))}
      >
        <span class={styles.icon}>
          <Icon glyph={iconPlus} />
        </span>
        {t('deck.newTask')}
      </button>
      <button
        type="button"
        class={styles.item}
        disabled={opener.opening() !== undefined}
        onClick={() => opener.open()}
      >
        <span class={styles.icon}>
          <Icon glyph={iconTerminal} />
        </span>
        {t('deck.terminal')}
      </button>
      <a
        class={styles.item}
        href={linkOf({ at: 'settings' })}
        aria-current={nav.place().at === 'settings' ? 'page' : undefined}
      >
        <span class={styles.icon}>
          <Icon glyph={iconSettings} />
        </span>
        {t('deck.nav.settings')}
      </a>
    </nav>
  );
}
