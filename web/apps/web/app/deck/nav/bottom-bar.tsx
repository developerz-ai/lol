// A phone's way around, under the thumb.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconArrowRightLeft } from '@ultimat3/ui/icons/arrow-right-left';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconServer } from '@ultimat3/ui/icons/server';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { Count } from '../parts/count';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import styles from './bottom-bar.module.scss';
import { useNav } from './nav';
import { useOpener } from './new-terminal';
import { linkOf } from './place';
import { startHere } from './start-here';

/** What one of them looks like: links and buttons alike. */
function Face(props: {
  readonly glyph: IconGlyph;
  readonly count?: number | undefined;
  readonly children: string;
}): JSX.Element {
  return (
    <>
      <span class={styles.icon}>
        <Icon glyph={props.glyph} />
        <Count of={props.count ?? 0} />
      </span>
      {props.children}
    </>
  );
}

export function BottomBar(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  return (
    <nav class={styles.bar} data-edge-bar aria-label={t('deck.nav.label')}>
      <a
        class={styles.item}
        href={linkOf({ at: 'fleet' })}
        aria-current={nav.place().at === 'fleet' ? 'page' : undefined}
      >
        <Face glyph={iconServer} count={deck.needs().length}>
          {t('deck.fleet.title')}
        </Face>
      </a>
      <button type="button" class={styles.item} onClick={() => nav.open({ name: 'side' })}>
        <Face glyph={iconArrowRightLeft}>{t('deck.switch.short')}</Face>
      </button>
      <button
        type="button"
        class={styles.item}
        onClick={() => nav.open(startHere(deck, nav.place()))}
      >
        <Face glyph={iconPlus}>{t('deck.newTask')}</Face>
      </button>
      <button
        type="button"
        class={styles.item}
        disabled={opener.opening() !== undefined}
        onClick={() => opener.open()}
      >
        <Face glyph={iconTerminal}>{t('deck.terminal')}</Face>
      </button>
      <a
        class={styles.item}
        href={linkOf({ at: 'settings' })}
        aria-current={nav.place().at === 'settings' ? 'page' : undefined}
      >
        <Face glyph={iconSettings}>{t('deck.nav.settings')}</Face>
      </a>
    </nav>
  );
}
