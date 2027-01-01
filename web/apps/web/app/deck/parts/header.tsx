// The top of a page: where one is, and what can be done there. On a phone it carries the way back
// and its words open the list of everything else; on a desktop the sidebar does both.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { iconChevronsUpDown } from '@ultimat3/ui/icons/chevrons-up-down';
import { createMemo, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { inView } from '../nav/new-terminal';
import { useDeck } from '../store/context';
import { IconButton } from './button';
import { Count } from './count';
import { Flag } from './flag';
import styles from './header.module.scss';
import { useT } from './text';

export interface PageHeaderProps {
  readonly title: string;
  /** Of a server: its country. */
  readonly country?: string | undefined;
  /** Beside the title: the state, the box. */
  readonly sub?: JSX.Element | undefined;
  readonly actions?: JSX.Element | undefined;
  /** The fleet has none. */
  readonly noBack?: boolean | undefined;
}

export function BackButton(): JSX.Element {
  const t = useT();
  const nav = useNav();
  return (
    <span class={styles.back}>
      <IconButton icon={iconChevronLeft} label={t('deck.back')} onClick={() => nav.back()} />
    </span>
  );
}

export function PageHeader(props: PageHeaderProps): JSX.Element {
  const t = useT();
  const nav = useNav();
  const deck = useDeck();
  /** What waits elsewhere. A task's page has no bar below that says it. */
  const elsewhere = createMemo((): number => {
    const place = nav.place();
    if (place.at !== 'session') return 0;
    const here = inView(deck, place)?.id;
    return deck.needs().filter((id) => id !== here).length;
  });
  return (
    <header class={styles.header}>
      <Show when={props.noBack !== true}>
        <BackButton />
      </Show>
      <div class={styles.words}>
        <h1 class={styles.title}>
          <Flag of={props.country} />
          {props.title}
        </h1>
        <button type="button" class={styles.switch} onClick={() => nav.open({ name: 'side' })}>
          <span class={styles.title}>
            <Flag of={props.country} />
            {props.title}
          </span>
          <Icon glyph={iconChevronsUpDown} class={styles.arrows} />
          <Count of={elsewhere()} />
          {/* After what stands there: by that it is called when somebody says what to press. */}
          <span class={styles.does}>, {t('deck.switch.open')}</span>
        </button>
        {/* Read once each: asked first whether they are there, they would be made twice, and one of
            the two would hear keys and answer them as well. */}
        <div class={styles.sub}>{props.sub}</div>
      </div>
      <div class={styles.actions}>{props.actions}</div>
    </header>
  );
}
