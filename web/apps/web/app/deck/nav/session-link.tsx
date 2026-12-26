// One task or terminal of the sidebar: which, and how it is.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { iconX } from '@ultimat3/ui/icons/x';
import type { Session } from '@web/protocol';
import { createEffect, createMemo, Show } from 'solid-js';
import { IconButton } from '../parts/button';
import { SessionStateView } from '../parts/session-state';
import { goalOf, terminalName } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import type { Row } from '../term/splits';
import { useCloser } from './closer';
import { useNav } from './nav';
import { inView, placeOfShell } from './new-terminal';
import { linkOf, type Place } from './place';
import styles from './sidebar.module.scss';
import { walk } from './walk';

export function SessionLink(props: {
  readonly id: DeckId;
  /** Among those that wait: apart from its server, so it names that in place of its goal. */
  readonly waits?: boolean | undefined;
  /** It shares a tab with the rows beside it. */
  readonly side?: Row['side'];
  /** What its server does with a key. */
  readonly onKey?: ((event: KeyboardEvent) => void) | undefined;
}): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const closer = useCloser();
  const t = useT();
  const session = createMemo(() => deck.session(props.id));
  const isShell = (): boolean => session()?.kind === 'shell';
  const place = createMemo((): Place => {
    const one = session();
    return one?.kind === 'shell' ? placeOfShell(one) : { at: 'session', session: props.id };
  });
  const here = createMemo((): 'page' | undefined =>
    inView(deck, nav.place())?.id === props.id ? 'page' : undefined,
  );
  const about = (one: Session): string => goalOf(one) ?? one.dir;
  const close = (): void => {
    const one = session();
    if (one !== undefined) closer.close(one.id, terminalName(one));
  };
  let row: HTMLElement | undefined;
  // With many of them the list scrolls: the one in view is seen there, however one came to it.
  createEffect(here, (is) => {
    if (is !== undefined && props.waits !== true) row?.scrollIntoView?.({ block: 'nearest' });
  });
  return (
    <Show when={session()}>
      {(one) => (
        <div
          class={
            [
              styles.row,
              { [styles.split ?? '']: props.side !== undefined },
              props.side === 'first' && styles.first,
              props.side === 'last' && styles.last,
            ] as string[]
          }
        >
          <a
            class={
              [
                styles.link,
                styles.session,
                { [styles.beside ?? '']: one().beside !== null, [styles.waits ?? '']: props.waits },
              ] as string[]
            }
            ref={(el) => {
              row = el;
            }}
            data-row
            onKeyDown={(event) => {
              if (event.key === 'Delete' && isShell()) close();
              walk(event);
              props.onKey?.(event);
            }}
            href={linkOf(place())}
            aria-current={here()}
            title={
              props.side === undefined ? about(one()) : t('deck.side.split', { what: about(one()) })
            }
          >
            <Show when={isShell()}>
              <Icon glyph={iconTerminal} class={styles.icon} />
            </Show>
            <span class={styles.name}>
              {isShell() ? terminalName(one()) : one().name}{' '}
              <Show when={!props.waits}>
                <span class={styles.goal}>
                  {isShell() ? one().runs != null && one().name : goalOf(one())}
                </span>
              </Show>
            </span>
            <Show when={props.waits && deck.box(one().box)?.name}>
              {(name) => (
                <span class={styles.dim} title={name()}>
                  {name()}
                </span>
              )}
            </Show>
            <Show when={!isShell()}>
              <span class={styles.state}>
                <SessionStateView session={one()} short />
              </span>
            </Show>
          </a>
          <Show when={isShell()}>
            <span class={styles.close}>
              <IconButton
                small
                icon={iconX}
                label={t('term.tabs.close', { name: terminalName(one()) })}
                onClick={close}
              />
            </span>
          </Show>
        </div>
      )}
    </Show>
  );
}
