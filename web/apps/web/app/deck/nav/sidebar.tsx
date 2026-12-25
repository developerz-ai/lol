// Every server with what runs on it, always in the same order: one click goes to any of it, and one
// press starts a task or a terminal. Folded it is a rail of icons.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconArrowRightLeft } from '@ultimat3/ui/icons/arrow-right-left';
import { iconPanelLeft } from '@ultimat3/ui/icons/panel-left';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createMemo, For, Show } from 'solid-js';
import { Button, IconButton } from '../parts/button';
import { Keys } from '../parts/keys';
import { Logo } from '../parts/logo';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { BoxGroup } from './box-group';
import { useNav } from './nav';
import { inView, useOpener } from './new-terminal';
import { linkOf, type Place } from './place';
import { SessionLink } from './session-link';
import { useSide } from './side';
import styles from './sidebar.module.scss';
import { startHere } from './start-here';

/** More of them push the servers away; the page of all servers has the rest. */
const MOST = 5;

/** The rows of the list, in the order they are seen: what the arrow keys walk. */
const ROW = 'a[data-row]';

export function Sidebar(): JSX.Element {
  const side = useSide();
  return (
    <aside class={styles.sidebar}>
      <Show when={side.narrow()} fallback={<Whole />}>
        <Rail />
      </Show>
    </aside>
  );
}

const useHere = (): ((place: Place) => 'page' | undefined) => {
  const nav = useNav();
  return (place) => (linkOf(nav.place()) === linkOf(place) ? 'page' : undefined);
};

/** Home, and the count of what waits. */
function Home(props: { readonly children: JSX.Element }): JSX.Element {
  const t = useT();
  const here = useHere();
  return (
    <a
      class={styles.brand}
      href={linkOf({ at: 'fleet' })}
      aria-label={t('deck.nav.home')}
      aria-current={here({ at: 'fleet' })}
    >
      {props.children}
    </a>
  );
}

function Count(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  return (
    <Show when={deck.needs().length > 0}>
      <span class={styles.count} title={t('deck.needs.count', { count: deck.needs().length })}>
        {deck.needs().length}
      </span>
    </Show>
  );
}

function Whole(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  const here = useHere();
  let list: HTMLElement | undefined;
  /** Where the two buttons on top start something, if that is clear. */
  const at = (): string | undefined => {
    const place = nav.place();
    const box = place.at === 'box' ? place.box : inView(deck, place)?.box;
    return box === undefined ? undefined : deck.box(box)?.name;
  };
  const on = (what: string): string => {
    const name = at();
    return name === undefined ? what : t('deck.side.on', { what, name });
  };
  const walk = (event: KeyboardEvent): void => {
    const step = { ArrowDown: 1, ArrowUp: -1 }[event.key];
    if (step === undefined || event.altKey || list === undefined) return;
    const rows = [...list.querySelectorAll<HTMLElement>(ROW)];
    const from = rows.indexOf(document.activeElement as HTMLElement);
    const next = rows[from + step];
    if (next === undefined) return;
    event.preventDefault();
    next.focus();
  };
  return (
    <>
      <div class={styles.head}>
        <Home>
          <Logo lit={deck.needs().length > 0} />
        </Home>
        <button type="button" class={styles.switch} onClick={() => nav.open({ name: 'switch' })}>
          <span class={styles.name}>{t('deck.switch.short')}</span>
          <Keys combo="mod+k" />
        </button>
        <IconButton
          icon={iconPanelLeft}
          label={t('deck.side.fold')}
          keys="alt+shift+b"
          onClick={() => side.toggle()}
        />
      </div>
      <div class={styles.start}>
        <Button
          wide
          kind="primary"
          icon={iconPlus}
          title={`${on(t('deck.newTask'))} (N)`}
          onClick={() => nav.open(startHere(deck, nav.place()))}
        >
          {t('deck.newTask')}
        </Button>
        <Button
          wide
          icon={iconTerminal}
          title={`${on(t('deck.newTerminal'))} (T)`}
          busy={opener.opening() !== undefined}
          onClick={() => opener.open()}
        >
          {t('deck.terminal')}
        </Button>
      </div>
      {/* biome-ignore lint/a11y/noNoninteractiveElementInteractions: the arrows walk its links */}
      <nav
        class={styles.list}
        aria-label={t('deck.nav.label')}
        ref={(el) => {
          list = el;
        }}
        onKeyDown={walk}
      >
        <a
          class={styles.link}
          data-row
          href={linkOf({ at: 'fleet' })}
          aria-current={here({ at: 'fleet' })}
        >
          <span class={styles.name}>{t('deck.fleet.title')}</span>
          <Count />
        </a>
        {/* The page of all servers begins with the same. */}
        <Show when={deck.needs().length > 0 && nav.place().at !== 'fleet'}>
          <Waiting />
        </Show>
        <For each={deck.boxIds()}>{(id) => <BoxGroup id={id} />}</For>
      </nav>
      <div class={styles.foot}>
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
    </>
  );
}

function Waiting(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const shown = createMemo((): readonly DeckId[] => deck.needs().slice(0, MOST));
  const more = (): number => deck.needs().length - shown().length;
  return (
    <section class={styles.group} aria-label={t('deck.needs.title')}>
      <For each={shown()}>{(id) => <SessionLink id={id} waits />}</For>
      <Show when={more() > 0}>
        <a class={[styles.link, styles.dim] as string[]} data-row href={linkOf({ at: 'fleet' })}>
          {t('deck.needs.more', { count: more() })}
        </a>
      </Show>
    </section>
  );
}

function Rail(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  return (
    <nav class={styles.rail} aria-label={t('deck.nav.label')}>
      <Home>
        <Count />
        <Show when={deck.needs().length === 0}>
          <Logo lit={false} />
        </Show>
      </Home>
      <IconButton
        icon={iconPanelLeft}
        label={t('deck.side.unfold')}
        keys="alt+shift+b"
        onClick={() => side.toggle()}
      />
      <IconButton
        icon={iconArrowRightLeft}
        label={t('deck.switch.open')}
        keys="mod+k"
        onClick={() => nav.open({ name: 'switch' })}
      />
      <IconButton
        icon={iconPlus}
        label={t('deck.newTask')}
        keys="alt+shift+n"
        onClick={() => nav.open(startHere(deck, nav.place()))}
      />
      <IconButton
        icon={iconTerminal}
        label={t('deck.newTerminal')}
        keys="alt+shift+t"
        disabled={opener.opening() !== undefined}
        onClick={() => opener.open()}
      />
      <span class={styles.below}>
        <IconButton
          icon={iconSettings}
          label={t('deck.nav.settings')}
          onClick={() => nav.go({ at: 'settings' })}
        />
      </span>
    </nav>
  );
}
