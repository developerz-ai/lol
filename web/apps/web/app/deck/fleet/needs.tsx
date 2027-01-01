// What waits for a person, the longest wait first, with enough words to decide what comes first.

import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { linkOf } from '../nav/place';
import { Button } from '../parts/button';
import { asShown } from '../parts/from-relay';
import { age, stateWord } from '../parts/session-state';
import { goalOf } from '../parts/state';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './needs.module.scss';

/** The question itself, the reason, or what it was asked to do. */
const whatItSays = (t: DeckTranslator, session: Session): string => {
  const [first, ...rest] = session.ask?.questions ?? [];
  if (session.state === 'asking' && first !== undefined) {
    return rest.length === 0
      ? first.q
      : t('deck.needs.questions', { first: first.q, count: rest.length });
  }
  if (session.state === 'blocked' && session.reason !== undefined) return session.reason;
  return goalOf(session) ?? session.reason ?? asShown(session.dir);
};

/** More than these push the servers off the page. */
const MOST = 5;

export function Needs(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [all, setAll] = createSignal(false);
  // Six in place of a button that shows one.
  const cut = (): boolean => !all() && deck.needs().length > MOST + 1;
  const shown = createMemo(() => (cut() ? deck.needs().slice(0, MOST) : deck.needs()));
  return (
    <section class={styles.needs} aria-labelledby="needs">
      <h2 class={styles.title} id="needs">
        {t('deck.needs.title')}
      </h2>
      <ul class={styles.list}>
        <For each={shown()}>{(id) => <Need id={id} />}</For>
      </ul>
      <Show when={cut()}>
        <Button small kind="quiet" onClick={() => setAll(true)}>
          {t('deck.needs.more', { count: deck.needs().length - MOST })}
        </Button>
      </Show>
    </section>
  );
}

function Need(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const session = createMemo(() => deck.session(props.id));
  return (
    <Show when={session()}>
      {(one) => (
        <li>
          <a class={styles.row} href={linkOf({ at: 'session', session: props.id })}>
            <span class={styles.state}>
              <mark class={styles.mark}>{stateWord(t, one())}</mark>
            </span>
            <span class={styles.where}>
              <span class={styles.name}>{one().name}</span>{' '}
              <span class={styles.box}>{deck.box(one().box)?.name}</span>
            </span>
            <span class={styles.says}>{whatItSays(t, one())}</span>
            <span class={styles.since}>{age(t, deck.now(), one().changedAt)}</span>
          </a>
        </li>
      )}
    </Show>
  );
}
