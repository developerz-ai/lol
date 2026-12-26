// One server of the sidebar: its row with what can be started there, and what runs on it.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createMemo, createUniqueId, For, Show } from 'solid-js';
import { IconButton } from '../parts/button';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { FoldArrow, Folded } from './fold';
import { useFollow } from './follow';
import { useNav } from './nav';
import { inView, useOpener } from './new-terminal';
import { linkOf } from './place';
import { SessionLink } from './session-link';
import { useSide } from './side';
import styles from './sidebar.module.scss';
import { startHere } from './start-here';
import { walk } from './walk';

const ALERT_WORDS = {
  disk: 'deck.short.disk',
  memory: 'deck.short.memory',
  load: 'deck.short.load',
  oom: 'deck.short.memory',
} as const;

export function BoxGroup(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  const follow = useFollow();
  const listId = createUniqueId();
  let head: HTMLElement | undefined;
  const box = createMemo(() => deck.box(props.id));
  const name = (): string => box()?.name ?? '';
  /** Each task with the terminals beside it, then the server's own. */
  const rows = createMemo((): readonly DeckId[] =>
    deck.sessionIds(props.id).flatMap((id) => [id, ...deck.beside(id)]),
  );
  const isShut = (): boolean => side.isShut(props.id);
  /** Folded it still shows the one in view: where one is is never hidden. */
  const shown = createMemo((): readonly DeckId[] => {
    if (!isShut()) return rows();
    const here = inView(deck, nav.place())?.id;
    return here !== undefined && rows().includes(here) ? [here] : [];
  });
  const trouble = (): string | undefined => {
    const state = box()?.state;
    if (state === 'offline') return t('deck.box.offline');
    if (state === 'refused') return t('deck.box.refused');
    const worst = box()?.care.alerts.find((alert) => alert.level === 'bad');
    return worst === undefined ? undefined : t(ALERT_WORDS[worst.kind]);
  };
  const here = (): 'page' | undefined => {
    const place = nav.place();
    return place.at === 'box' && place.box === props.id ? 'page' : undefined;
  };
  const fold = (event: KeyboardEvent): void => {
    const shut = { ArrowLeft: true, ArrowRight: false }[event.key];
    if (shut === undefined || event.altKey || rows().length === 0) return;
    event.preventDefault();
    side.shut(props.id, shut);
    // From a row that goes away the focus goes to its server.
    if (shut) head?.focus();
  };
  return (
    <div class={styles.group}>
      <div class={styles.box}>
        <Show when={rows().length > 0} fallback={<span class={styles.unfolded} />}>
          <FoldArrow id={props.id} controls={listId} />
        </Show>
        <a
          class={styles.link}
          data-row
          ref={(el) => {
            head = el;
          }}
          onKeyDown={(event) => {
            walk(event);
            fold(event);
          }}
          onClick={follow}
          href={linkOf({ at: 'box', box: props.id })}
          aria-current={here()}
        >
          <span class={styles.name}>{name()}</span>
          <Show
            when={trouble()}
            fallback={
              <Show
                when={box()?.state === 'setup'}
                fallback={
                  <Show when={isShut()}>
                    <Folded id={props.id} />
                  </Show>
                }
              >
                <span class={styles.dim}>{t('deck.box.settingUp')}</span>
              </Show>
            }
          >
            {(says) => <span class={[styles.dim, styles.bad] as string[]}>{says()}</span>}
          </Show>
        </a>
        <Show when={box()?.state === 'online'}>
          <span class={styles.tools}>
            <IconButton
              small
              icon={iconTerminal}
              label={t('deck.side.on', { what: t('deck.newTerminal'), name: name() })}
              disabled={opener.opening() !== undefined}
              onClick={() => opener.open(props.id)}
            />
            <IconButton
              small
              icon={iconPlus}
              label={t('deck.side.on', { what: t('deck.newTask'), name: name() })}
              onClick={() => nav.open(startHere(deck, nav.place(), props.id))}
            />
          </span>
        </Show>
      </div>
      <div id={listId} hidden={shown().length === 0}>
        <For each={shown()}>{(id) => <SessionLink id={id} onKey={fold} />}</For>
      </div>
    </div>
  );
}
