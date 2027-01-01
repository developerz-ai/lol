// The terminals of a server that belong to no task, on one page: from one to the next nothing is
// made anew.

import type { JSX } from '@solidjs/web';
import type { Session } from '@web/protocol';
import { createEffect, createMemo, createSignal, Show, untrack } from 'solid-js';
import { AboutButton } from '../aside/about-button';
import { Beside } from '../aside/beside';
import { useNav } from '../nav/nav';
import { linkOf, type Place } from '../nav/place';
import { hostBeside } from '../parts/address';
import { LinkButton } from '../parts/button';
import { asShown } from '../parts/from-relay';
import { PageHeader } from '../parts/header';
import { PathText } from '../parts/path-text';
import { ServerNow } from '../parts/server-now';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { Desk } from './desk-view';
import styles from './shells-page.module.scss';

export function ShellsPage(props: {
  readonly box: DeckId;
  /** The one the address names. */
  readonly shell: DeckId;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const { box } = props;
  const shells = createMemo(() =>
    deck.sessionIds(box).filter((id) => deck.session(id)?.kind === 'shell'),
  );
  /** The last one went: none of them is a place to go back to. */
  const isOver = (place: Place): boolean => {
    if (place.at !== 'session') return false;
    const session = untrack(() => deck.session(place.session));
    return session === undefined || (session.kind === 'shell' && session.box === box);
  };
  const [empty, setEmpty] = createSignal(false);
  // A step back would close a sheet that somebody writes in: the page waits for it.
  const leaves = createMemo(() => empty() && nav.sheet() === undefined);
  createEffect(leaves, (now) => {
    if (now) nav.back(isOver);
  });
  /** What runs in front, and where. */
  const front = createMemo((before: Session | undefined) => deck.session(props.shell) ?? before);
  return (
    <div class={styles.page}>
      <PageHeader
        title={deck.box(box)?.name ?? t('deck.terminal')}
        sub={
          <Show when={front()}>
            {(shell) => (
              <span class={styles.where} title={asShown(shell().dir)}>
                <Show when={hostBeside(deck.box(box))}>
                  {(host) => <span class={styles.host}>{host()} · </span>}
                </Show>
                <Show when={shell().runs}>{(runs) => <span>{runs()} · </span>}</Show>
                <PathText path={shell().name} />
              </span>
            )}
          </Show>
        }
        actions={
          <>
            <ServerNow box={box} />
            <span class={styles.server}>
              <LinkButton small kind="quiet" href={linkOf({ at: 'box', box })}>
                {t('session.head.server', { box: deck.box(box)?.name ?? '' })}
              </LinkButton>
            </span>
            <AboutButton />
          </>
        }
      />
      <Beside front={front()} title={t('deck.about.label')}>
        <Desk
          of={box}
          panes={shells()}
          asked={props.shell}
          onGo={(session) => nav.go({ at: 'session', session }, { replace: true })}
          onEmpty={() => setEmpty(true)}
        />
      </Beside>
    </div>
  );
}
