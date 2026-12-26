// One task or terminal of the sidebar: which, and how it is.

import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createEffect, createMemo, Show } from 'solid-js';
import { SessionWords } from '../parts/session-words';
import { goalOf } from '../parts/state';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useFollow } from './follow';
import { useNav } from './nav';
import { inView, placeOfShell } from './new-terminal';
import { linkOf, type Place } from './place';
import styles from './sidebar.module.scss';
import { walk } from './walk';

export function SessionLink(props: {
  readonly id: DeckId;
  /** Among those that wait: apart from its server, so it names that too. */
  readonly waits?: boolean | undefined;
  /** What its server does with a key. */
  readonly onKey?: ((event: KeyboardEvent) => void) | undefined;
}): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const follow = useFollow();
  const session = createMemo(() => deck.session(props.id));
  const place = createMemo((): Place => {
    const one = session();
    return one?.kind === 'shell' ? placeOfShell(one) : { at: 'session', session: props.id };
  });
  const here = createMemo((): 'page' | undefined =>
    inView(deck, nav.place())?.id === props.id ? 'page' : undefined,
  );
  /** All of what may be cut: what it does, and its folder. */
  const about = (one: Session): string =>
    [one.kind === 'shell' ? null : goalOf(one), one.dir].filter(Boolean).join('\n');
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
          onClick={follow}
          href={linkOf(place())}
          aria-current={here()}
          title={about(one())}
        >
          <SessionWords
            session={one()}
            on={props.waits === true ? deck.box(one().box)?.name : undefined}
          />
        </a>
      )}
    </Show>
  );
}
