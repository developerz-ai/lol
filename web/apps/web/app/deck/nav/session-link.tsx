// One task or terminal of the sidebar: which, and how it is.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createEffect, createMemo, Show } from 'solid-js';
import { SessionStateView } from '../parts/session-state';
import { goalOf, terminalName } from '../parts/state';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useNav } from './nav';
import { inView, placeOfShell } from './new-terminal';
import { linkOf, type Place } from './place';
import styles from './sidebar.module.scss';
import { walk } from './walk';

export function SessionLink(props: {
  readonly id: DeckId;
  /** Among those that wait: apart from its server, so it names that in place of its goal. */
  readonly waits?: boolean | undefined;
  /** What its server does with a key. */
  readonly onKey?: ((event: KeyboardEvent) => void) | undefined;
}): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const session = createMemo(() => deck.session(props.id));
  const isShell = (): boolean => session()?.kind === 'shell';
  const place = createMemo((): Place => {
    const one = session();
    return one?.kind === 'shell' ? placeOfShell(one) : { at: 'session', session: props.id };
  });
  const here = createMemo((): 'page' | undefined =>
    inView(deck, nav.place())?.id === props.id ? 'page' : undefined,
  );
  let row: HTMLElement | undefined;
  // With many of them the list scrolls: the one in view is seen there, however one came to it.
  createEffect(here, (is) => {
    if (is !== undefined && props.waits !== true) row?.scrollIntoView?.({ block: 'nearest' });
  });
  return (
    <Show when={session()}>
      {(one) => (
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
            walk(event);
            props.onKey?.(event);
          }}
          href={linkOf(place())}
          aria-current={here()}
          title={goalOf(one()) ?? one().dir}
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
      )}
    </Show>
  );
}
