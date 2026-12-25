// Every server with its tasks, always in the same order: one click goes to any of them.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { createMemo, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { Keys } from '../parts/keys';
import { Logo } from '../parts/logo';
import { SessionStateView } from '../parts/session-state';
import { goalOf } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useNav } from './nav';
import { linkOf, type Place } from './place';
import styles from './sidebar.module.scss';
import { startHere } from './start-here';

const ALERT_WORDS = {
  disk: 'deck.short.disk',
  memory: 'deck.short.memory',
  load: 'deck.short.load',
  oom: 'deck.short.memory',
} as const;

export function Sidebar(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const at = (place: Place): 'page' | undefined =>
    linkOf(nav.place()) === linkOf(place) ? 'page' : undefined;
  return (
    <aside class={styles.sidebar}>
      <div class={styles.head}>
        <a
          class={styles.brand}
          href={linkOf({ at: 'fleet' })}
          aria-label={t('deck.nav.home')}
          aria-current={at({ at: 'fleet' })}
        >
          <Logo lit={deck.needs().length > 0} />
        </a>
        <button type="button" class={styles.switch} onClick={() => nav.open({ name: 'switch' })}>
          <span>{t('deck.switch.short')}</span>
          <Keys combo="mod+k" />
        </button>
      </div>
      <nav class={styles.list} aria-label={t('deck.nav.label')}>
        <a class={styles.link} href={linkOf({ at: 'fleet' })} aria-current={at({ at: 'fleet' })}>
          <span class={styles.name}>{t('deck.fleet.title')}</span>
          <Show when={deck.needs().length > 0}>
            <span
              class={styles.count}
              title={t('deck.needs.count', { count: deck.needs().length })}
            >
              {deck.needs().length}
            </span>
          </Show>
        </a>
        <For each={deck.boxIds()}>{(id) => <BoxGroup id={id} />}</For>
      </nav>
      <div class={styles.foot}>
        <Button
          wide
          kind="primary"
          icon={iconPlus}
          onClick={() => nav.open(startHere(deck, nav.place()))}
        >
          {t('deck.newTask')}
        </Button>
        <a
          class={styles.link}
          href={linkOf({ at: 'settings' })}
          aria-current={nav.place().at === 'settings' ? 'page' : undefined}
        >
          <Icon glyph={iconSettings} />
          <span class={styles.name}>{t('deck.nav.settings')}</span>
          <span class={styles.dim}>{deck.me()?.login}</span>
        </a>
      </div>
    </aside>
  );
}

function BoxGroup(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const box = createMemo(() => deck.box(props.id));
  const word = (): string | undefined => {
    const state = box()?.state;
    if (state === 'offline') return t('deck.box.offline');
    if (state === 'refused') return t('deck.box.refused');
    if (state === 'setup') return t('deck.box.settingUp');
    const worst = box()?.care.alerts.find((alert) => alert.level === 'bad');
    return worst === undefined ? undefined : t(ALERT_WORDS[worst.kind]);
  };
  const here = (): 'page' | undefined => {
    const place = nav.place();
    return place.at === 'box' && place.box === props.id ? 'page' : undefined;
  };
  return (
    <div class={styles.group}>
      <a
        class={[styles.link, styles.box] as string[]}
        href={linkOf({ at: 'box', box: props.id })}
        aria-current={here()}
      >
        <span class={styles.name}>{box()?.name}</span>
        <Show when={word()}>
          {(says) => (
            <span
              class={[styles.dim, { [styles.bad ?? '']: box()?.state !== 'setup' }] as string[]}
            >
              {says()}
            </span>
          )}
        </Show>
      </a>
      <For each={deck.sessionIds(props.id)}>{(id) => <SessionLink id={id} />}</For>
    </div>
  );
}

function SessionLink(props: { readonly id: DeckId }): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const session = createMemo(() => deck.session(props.id));
  const here = (): 'page' | undefined => {
    const place = nav.place();
    return place.at === 'session' && place.session === props.id ? 'page' : undefined;
  };
  return (
    <Show when={session()}>
      {(one) => (
        <a
          class={[styles.link, styles.session] as string[]}
          href={linkOf({ at: 'session', session: props.id })}
          aria-current={here()}
          title={goalOf(one()) ?? one().dir}
        >
          <span class={styles.name}>
            {one().name} <span class={styles.goal}>{goalOf(one())}</span>
          </span>
          <span class={styles.state}>
            <SessionStateView session={one()} short />
          </span>
        </a>
      )}
    </Show>
  );
}
