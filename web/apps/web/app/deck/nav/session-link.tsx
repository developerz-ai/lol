// One task or terminal of the sidebar: which, and how it is.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createMemo, Show } from 'solid-js';
import { SessionStateView } from '../parts/session-state';
import { goalOf, terminalName } from '../parts/state';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useNav } from './nav';
import { placeOfShell } from './new-terminal';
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
  const here = (): 'page' | undefined => {
    const now = nav.place();
    if (now.at !== 'session') return undefined;
    // On a task's page its row is lit, or that of the shell which is in front there.
    const front = now.tab !== undefined && deck.session(now.tab) ? now.tab : now.session;
    return front === props.id ? 'page' : undefined;
  };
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
            <span class={styles.goal}>
              {props.waits === true
                ? deck.box(one().box)?.name
                : isShell()
                  ? one().runs != null && one().name
                  : goalOf(one())}
            </span>
          </span>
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
