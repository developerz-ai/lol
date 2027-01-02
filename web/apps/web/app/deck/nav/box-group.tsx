// One server of the sidebar: its row with what can be started there, and what runs on it.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createMemo, createUniqueId, For, Show } from 'solid-js';
import { hostBeside } from '../parts/address';
import { IconButton } from '../parts/button';
import { Flag } from '../parts/flag';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { type Desk, readDesk } from '../term/desk';
import { type Row, shellRows, taskRows, useDesks } from '../term/splits';
import { FoldArrow, Folded, NoArrow } from './fold';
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
} as const;

export function BoxGroup(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const desks = useDesks();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  const listId = createUniqueId();
  let head: HTMLElement | undefined;
  const box = createMemo(() => deck.box(props.id));
  const name = (): string => box()?.name ?? '';
  /** Each task with the terminals beside it, then the server's own. */
  const rows = createMemo((): readonly Row[] => {
    const all = deck.sessionIds(props.id);
    const isShell = (id: DeckId): boolean => deck.session(id)?.kind === 'shell';
    const kept = (of: DeckId): Desk => readDesk(() => desks, of);
    return [
      ...all.filter((id) => !isShell(id)).flatMap((id) => taskRows(kept(id), id, deck.beside(id))),
      ...shellRows(kept(props.id), all.filter(isShell)),
    ];
  });
  const isShut = (): boolean => side.isShut(props.id);
  /** Folded it still shows the one in view: where one is is never hidden. */
  const shown = createMemo((): readonly Row[] => {
    if (!isShut()) return rows();
    const here = inView(deck, nav.place())?.id;
    return rows()
      .filter(({ id }) => id === here)
      .map(({ id }) => ({ id }));
  });
  /** New, and waiting for a yes to its host key: a question, no trouble. */
  const isNew = (): boolean => box()?.state === 'refused' && box()?.why?.isFirst === true;
  const trouble = (): string | undefined => {
    const state = box()?.state;
    if (isNew()) return t('deck.box.first');
    if (state === 'offline') return t('deck.box.offline');
    if (state === 'refused') return t('deck.box.refused');
    // What is so now. A program that was killed is over: the server's page tells it, with its time.
    for (const { kind, level } of box()?.care.alerts ?? []) {
      if (level === 'bad' && kind !== 'oom') return t(ALERT_WORDS[kind]);
    }
    return undefined;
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
        <Show when={rows().length > 0} fallback={<NoArrow />}>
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
          href={linkOf({ at: 'box', box: props.id })}
          title={hostBeside(box())}
          aria-current={here()}
        >
          <span class={styles.who}>
            <span class={styles.called}>
              <Flag of={box()?.country} />
              {name()}
            </span>{' '}
            <Show when={hostBeside(box())}>
              {(host) => <span class={styles.host}>{host()}</span>}
            </Show>
          </span>{' '}
          <span class={styles.end}>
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
              {(says) => (
                <span class={[styles.dim, { [styles.bad ?? '']: !isNew() }] as string[]}>
                  {says()}
                </span>
              )}
            </Show>
          </span>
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
        <For each={shown()} keyed={(row) => row.id}>
          {(row) => <SessionLink id={row().id} side={row().side} onKey={fold} />}
        </For>
      </div>
    </div>
  );
}
