// One task of a server on the bird's-eye view: where, what, how far.

import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createMemo, Show } from 'solid-js';
import { placeOfShell } from '../nav/new-terminal';
import { linkOf } from '../nav/place';
import { asShown } from '../parts/from-relay';
import { PathText } from '../parts/path-text';
import { SessionStateView } from '../parts/session-state';
import { commandOf } from '../parts/session-words';
import { goalOf, isActive } from '../parts/state';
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
  const isShell = (): boolean => session()?.kind === 'shell';
  return (
    <Show when={session()}>
      {(one) => (
        <li>
          <a
            class={styles.row}
            href={linkOf(isShell() ? placeOfShell(one()) : { at: 'session', session: props.id })}
          >
            <span
              class={
                [styles.name, { [styles.quiet ?? '']: isShell() && !isActive(one()) }] as string[]
              }
            >
              {isShell() ? commandOf(t, one()) : one().name}
            </span>
            {/* What it was asked to do, or where a terminal is. */}
            <span
              class={[styles.goal, { [styles.folder ?? '']: isShell() }] as string[]}
              title={isShell() ? asShown(one().dir) : (goalOf(one()) ?? undefined)}
            >
              <Show when={isShell()} fallback={commandOf(t, one())}>
                <PathText path={one().name} />
              </Show>
            </span>
            <span class={styles.prs}>{prWords(t, one())}</span>
            <span class={styles.state}>
              {/* At its prompt its first words say that it is a terminal. */}
              <Show when={!isShell() || isActive(one())}>
                <SessionStateView session={one()} />
              </Show>
            </span>
          </a>
        </li>
      )}
    </Show>
  );
}
