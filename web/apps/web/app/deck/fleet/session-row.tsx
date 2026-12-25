// One task of a server on the bird's-eye view: where, what, how far.

import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createMemo, Show } from 'solid-js';
import { placeOfShell } from '../nav/new-terminal';
import { linkOf } from '../nav/place';
import { SessionStateView } from '../parts/session-state';
import { goalOf, terminalName } from '../parts/state';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './session-row.module.scss';

/** `#412`, or how many there are. */
const prWords = (t: DeckTranslator, session: Session): string => {
  const [first, ...rest] = session.prs;
  if (first === undefined) return '';
  return rest.length === 0 ? `#${first.number}` : t('deck.prs', { count: session.prs.length });
};

export function SessionRow(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const session = createMemo(() => deck.session(props.id));
  /** What it was asked to do, or where a terminal is when its name is a program's. */
  const more = (one: Session): string => {
    if (one.kind === 'shell') return terminalName(one) === one.name ? '' : one.name;
    return goalOf(one) ?? t('deck.noGoal');
  };
  return (
    <Show when={session()}>
      {(one) => (
        <li>
          <a
            class={styles.row}
            href={linkOf(
              one().kind === 'shell' ? placeOfShell(one()) : { at: 'session', session: props.id },
            )}
          >
            <span class={styles.name}>
              {one().kind === 'shell' ? terminalName(one()) : one().name}
            </span>
            <span class={styles.goal} title={goalOf(one()) ?? undefined}>
              {more(one())}
            </span>
            <span class={styles.prs}>{prWords(t, one())}</span>
            <span class={styles.state}>
              <SessionStateView session={one()} />
            </span>
          </a>
        </li>
      )}
    </Show>
  );
}
