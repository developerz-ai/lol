// Every server with what runs on it, always in the same order: one click goes to any of it, and one
// press starts a task or a terminal. Folded it is a rail of icons.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconArrowRightLeft } from '@ultimat3/ui/icons/arrow-right-left';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconKeyboard } from '@ultimat3/ui/icons/keyboard';
import { iconPanelLeft } from '@ultimat3/ui/icons/panel-left';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { createMemo, For, Show } from 'solid-js';
import { Button, IconButton } from '../parts/button';
import { Count } from '../parts/count';
import { Keys } from '../parts/keys';
import { Logo } from '../parts/logo';
import { createMedia, LARGE } from '../parts/media';
import { Splitter } from '../parts/splitter';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { BoxGroup } from './box-group';
import { useNav } from './nav';
import { inView, useOpener } from './new-terminal';
import { linkOf, type Place } from './place';
import { SessionLink } from './session-link';
import { LEFT, useSide } from './side';
import styles from './sidebar.module.scss';
import { startHere } from './start-here';
import { walk } from './walk';

/** More of them push the servers away; the page of all servers has the rest. */
const MOST = 5;

/** As it was made, in rem: a large window has more room to spare. */
const MADE = { small: 16.5, large: 18.5 } as const;

export function Sidebar(): JSX.Element {
  const t = useT();
  const side = useSide();
  const large = createMedia(LARGE);
  const width = (): number => side.width() ?? (large() ? MADE.large : MADE.small);
  return (
    <aside
      class={[styles.sidebar, { [styles.narrow ?? '']: side.narrow() }] as string[]}
      style={{ '--side': `${width()}rem` }}
      data-sidebar
    >
      <Show when={side.narrow()} fallback={<Whole />}>
        <Rail />
      </Show>
      <Show when={!side.narrow()}>
        <Splitter
          of="start"
          label={t('deck.side.width')}
          value={width()}
          least={LEFT.least}
          most={LEFT.most}
          onChange={side.resize}
          onReset={() => side.resize(undefined, true)}
        />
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

function useCurrentBox(): () => DeckId | undefined {
  const nav = useNav();
  const deck = useDeck();
  return createMemo(() => {
    const place = nav.place();
    return place.at === 'box' ? place.box : inView(deck, place)?.box;
  });
}

function Whole(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  const current = useCurrentBox();
  const at = (): string | undefined => {
    const box = current();
    return box === undefined ? undefined : deck.box(box)?.name;
  };
  const on = (what: string): string => {
    const name = at();
    return name === undefined ? what : t('deck.side.on', { what, name });
  };
  return (
    <>
      <div class={styles.head}>
        <Home>
          <Logo lit={deck.needs().length > 0} />
        </Home>
        <button type="button" class={styles.switch} onClick={() => nav.open({ name: 'switch' })}>
          <span class={styles.name}>{t('deck.switch.short')}</span>
          <Keys of="switch" />
        </button>
        <IconButton
          icon={iconPanelLeft}
          label={t('deck.side.fold')}
          keys="side"
          onClick={() => side.toggle()}
        />
      </div>
      <div class={styles.start}>
        <Button
          wide
          kind="primary"
          icon={iconPlus}
          title={on(t('deck.newTask'))}
          keys="newTask"
          onClick={() => nav.open(startHere(deck, nav.place()))}
        >
          {t('deck.newTask')}
        </Button>
        <Button
          wide
          icon={iconTerminal}
          title={on(t('deck.newTerminal'))}
          keys="newTerminal"
          busy={opener.opening() !== undefined}
          onClick={() => opener.open()}
        >
          {t('deck.terminal')}
        </Button>
        <Show when={at() !== undefined}>
          <IconButton
            small
            icon={iconChevronDown}
            label={t('deck.switch.pick')}
            disabled={opener.opening() !== undefined}
            onClick={() => nav.open({ name: 'switch', pick: 'terminal' })}
          />
        </Show>
      </div>
      <SideList />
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
        <KeysButton />
      </div>
    </>
  );
}

/** What waits, then every server with what runs on it. */
export function SideList(props: {
  /** In a sheet over the page. */
  readonly over?: boolean | undefined;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const here = useHere();
  return (
    <nav
      class={[styles.list, { [styles.over ?? '']: props.over === true }] as string[]}
      aria-label={t('deck.nav.label')}
    >
      <a
        class={styles.link}
        data-row
        onKeyDown={walk}
        href={linkOf({ at: 'fleet' })}
        aria-current={here({ at: 'fleet' })}
      >
        <span class={styles.name}>{t('deck.fleet.title')}</span>
        <Count of={deck.needs().length} />
      </a>
      {/* The page of all servers begins with the same. */}
      <Show when={deck.needs().length > 0 && (props.over === true || nav.place().at !== 'fleet')}>
        <Waiting />
      </Show>
      <For each={deck.boxIds()}>{(id) => <BoxGroup id={id} />}</For>
    </nav>
  );
}

function Waiting(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const shown = createMemo((): readonly DeckId[] => deck.needs().slice(0, MOST));
  const more = (): number => deck.needs().length - shown().length;
  return (
    <section class={styles.group} aria-label={t('deck.needs.title')}>
      <h2 class={styles.heading}>{t('deck.needs.title')}</h2>
      <For each={shown()}>{(id) => <SessionLink id={id} waits />}</For>
      <Show when={more() > 0}>
        <a
          class={[styles.link, styles.dim] as string[]}
          data-row
          onKeyDown={walk}
          href={linkOf({ at: 'fleet' })}
        >
          {t('deck.needs.more', { count: more() })}
        </a>
      </Show>
    </section>
  );
}

/** The one way to the sheet of keys for a hand that does not know of it; a finger has no keys. */
export function KeysButton(): JSX.Element {
  const t = useT();
  const nav = useNav();
  return (
    <span class={styles.keys}>
      <IconButton
        small
        icon={iconKeyboard}
        label={t('deck.keys.title')}
        keys="keys"
        onClick={() => nav.open({ name: 'keys' })}
      />
    </span>
  );
}

function Rail(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const side = useSide();
  const opener = useOpener();
  const current = useCurrentBox();
  return (
    <nav class={styles.rail} aria-label={t('deck.nav.label')}>
      <Home>
        <Count of={deck.needs().length} />
        <Show when={deck.needs().length === 0}>
          <Logo lit={false} />
        </Show>
      </Home>
      <IconButton
        icon={iconPanelLeft}
        label={t('deck.side.unfold')}
        keys="side"
        onClick={() => side.toggle()}
      />
      <IconButton
        icon={iconArrowRightLeft}
        label={t('deck.switch.open')}
        keys="switch"
        onClick={() => nav.open({ name: 'switch' })}
      />
      <IconButton
        icon={iconPlus}
        label={t('deck.newTask')}
        keys="newTask"
        onClick={() => nav.open(startHere(deck, nav.place()))}
      />
      <IconButton
        icon={iconTerminal}
        label={t('deck.newTerminal')}
        keys="newTerminal"
        disabled={opener.opening() !== undefined}
        onClick={() => opener.open()}
      />
      <div class={styles.shortcuts}>
        <For each={deck.boxIds()}>
          {(id, index) => (
            <a
              class={styles.link}
              href={linkOf({ at: 'box', box: id })}
              title={deck.box(id)?.name}
              aria-label={deck.box(id)?.name}
              aria-current={current() === id ? 'location' : undefined}
            >
              {index() + 1}
            </a>
          )}
        </For>
      </div>
      <span class={styles.below}>
        <KeysButton />
        <IconButton
          icon={iconSettings}
          label={t('deck.nav.settings')}
          onClick={() => nav.go({ at: 'settings' })}
        />
      </span>
    </nav>
  );
}
