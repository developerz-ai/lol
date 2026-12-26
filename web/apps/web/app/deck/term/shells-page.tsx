// The terminals of a server that belong to no task, on one page: from one to the next nothing is
// made anew.

import type { JSX } from '@solidjs/web';
import { createEffect, createMemo, createSignal, untrack } from 'solid-js';
import { useNav } from '../nav/nav';
import { linkOf, type Place } from '../nav/place';
import { LinkButton } from '../parts/button';
import { PageHeader } from '../parts/header';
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
  const where = createMemo((before: string | undefined) => {
    const shell = deck.session(props.shell);
    if (shell === undefined) return before;
    return shell.runs == null ? shell.dir : `${shell.runs} · ${shell.dir}`;
  });
  return (
    <div class={styles.page}>
      <PageHeader
        title={deck.box(box)?.name ?? t('term.tabs.terminal')}
        sub={<span class={styles.where}>{where()}</span>}
        actions={
          <LinkButton small kind="quiet" href={linkOf({ at: 'box', box })}>
            {t('session.head.server', { box: deck.box(box)?.name ?? '' })}
          </LinkButton>
        }
      />
      <div class={styles.body}>
        <Desk
          of={box}
          panes={shells()}
          asked={props.shell}
          onGo={(session) => nav.go({ at: 'session', session }, { replace: true })}
          onEmpty={() => setEmpty(true)}
        />
      </div>
    </div>
  );
}
