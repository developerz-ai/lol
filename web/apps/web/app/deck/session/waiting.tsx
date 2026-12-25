// Before lol is there: in the queue of its server, with who holds the places, or on its way.
import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createMemo, For, Show } from 'solid-js';
import { linkOf } from '../nav/place';
import { Button } from '../parts/button';
import { SessionStateView } from '../parts/session-state';
import { goalOf } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { useActions } from './actions';
import { useSession } from './feed-context';
import { placeOf } from './queue';
import { Said } from './rows';
import styles from './waiting.module.scss';

export function Queued(props: { readonly busy: boolean }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const actions = useActions();
  const { session } = useSession();
  const box = createMemo(() => deck.box(session().box));
  const name = (): string => box()?.name ?? '';
  const place = createMemo(() =>
    placeOf(
      session(),
      deck
        .sessionIds(session().box)
        .map((id) => deck.session(id))
        .filter((each): each is Session => each !== undefined),
    ),
  );
  return (
    <div class={styles.waiting}>
      <Show when={session().goal}>{(goal) => <Said text={goal()} note="" />}</Show>
      <section class={styles.about}>
        <h2 class={styles.title}>{t('session.wait.title', { box: name() })}</h2>
        <p class={styles.words}>
          {place().before === 0
            ? t('session.wait.next')
            : t('session.wait.place', { count: place().before })}
        </p>
        <p class={styles.words}>
          {t('session.wait.limit', { count: box()?.limit ?? place().working.length, box: name() })}
        </p>
        <ul class={styles.others}>
          <For each={place().working} keyed={(each) => each.id}>
            {(each) => (
              <li>
                <a class={styles.other} href={linkOf({ at: 'session', session: each().id })}>
                  <span class={styles.name}>{each().name}</span>
                  <span class={styles.goal}>{goalOf(each()) ?? ''}</span>
                  <SessionStateView session={each()} />
                </a>
              </li>
            )}
          </For>
        </ul>
        <div class={styles.actions}>
          <Button busy={props.busy} onClick={() => actions.goOn()}>
            {t('session.wait.start', { ordinal: place().working.length + 1, box: name() })}
          </Button>
          <Button onClick={() => actions.close()}>{t('session.wait.drop')}</Button>
        </div>
        <p class={styles.note}>{t('session.wait.startHint')}</p>
      </section>
    </div>
  );
}

/** lol is not there yet: a few seconds in which there is nothing to do. */
export function Starting(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { session } = useSession();
  const box = (): string => deck.box(session().box)?.name ?? '';
  return (
    <section class={styles.about}>
      <h2 class={styles.title}>{t('session.wait.starting', { box: box() })}</h2>
      <p class={styles.words}>{t('session.wait.startingWords')}</p>
    </section>
  );
}

/** It stopped and lol wrote no report about it: why, and the one button that goes on. */
export function Halted(props: { readonly busy: boolean }): JSX.Element {
  const t = useT();
  const actions = useActions();
  const { session } = useSession();
  const title = (): string => {
    if (session().state === 'blocked') return t('session.end.blocked');
    return session().state === 'paused' ? t('session.end.paused') : t('session.end.stopped');
  };
  return (
    <section class={styles.about}>
      <h2 class={styles.title}>
        <Show when={session().state === 'blocked'} fallback={title()}>
          <mark class={styles.needs}>{title()}</mark>
        </Show>
      </h2>
      <Show when={session().reason}>{(reason) => <p class={styles.words}>{reason()}</p>}</Show>
      <div class={styles.actions}>
        <Button kind="primary" busy={props.busy} onClick={() => actions.goOn()}>
          {t('session.end.goOn')}
        </Button>
        <Button onClick={() => actions.close()}>{t('session.end.close')}</Button>
      </div>
    </section>
  );
}

/** Its process is gone: why, and the one button that goes on. */
export function Ended(props: { readonly busy: boolean }): JSX.Element {
  const t = useT();
  const actions = useActions();
  const { session } = useSession();
  return (
    <section class={styles.about}>
      <h2 class={styles.title}>{t('session.ended.title')}</h2>
      <Show when={session().reason}>{(reason) => <p class={styles.words}>{reason()}</p>}</Show>
      <p class={styles.words}>{t('session.ended.words')}</p>
      <div class={styles.actions}>
        <Button kind="primary" busy={props.busy} onClick={() => actions.goOn()}>
          {t('session.ended.resume')}
        </Button>
        <Button onClick={() => actions.close()}>{t('session.end.close')}</Button>
      </div>
    </section>
  );
}
