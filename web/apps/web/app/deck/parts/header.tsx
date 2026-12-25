// The top of a page: where one is, and what can be done there. On a phone it carries the way back
// and its title opens the switcher; on a desktop the sidebar does both.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { iconChevronsUpDown } from '@ultimat3/ui/icons/chevrons-up-down';
import { Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { IconButton } from './button';
import styles from './header.module.scss';
import { useT } from './text';

export interface PageHeaderProps {
  readonly title: string;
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
  return (
    <header class={styles.header}>
      <Show when={props.noBack !== true}>
        <BackButton />
      </Show>
      <div class={styles.words}>
        <h1 class={styles.title}>{props.title}</h1>
        <button
          type="button"
          class={styles.switch}
          aria-label={t('deck.switch.open')}
          onClick={() => nav.open({ name: 'switch' })}
        >
          <span class={styles.title} aria-hidden="true">
            {props.title}
          </span>
          <Icon glyph={iconChevronsUpDown} class={styles.arrows} />
        </button>
        <Show when={props.sub}>
          <div class={styles.sub}>{props.sub}</div>
        </Show>
      </div>
      <Show when={props.actions}>
        <div class={styles.actions}>{props.actions}</div>
      </Show>
    </header>
  );
}
