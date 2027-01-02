// What a page shows of its terminals: the tabs, the panes of the one in front, and the buttons and
// keys that split, close and walk them. A task's page has the agent among them.

import type { JSX } from '@solidjs/web';
import type { IconGlyph } from '@ultimat3/ui';
import { iconColumns2 } from '@ultimat3/ui/icons/columns-2';
import { iconFolder } from '@ultimat3/ui/icons/folder';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconRows2 } from '@ultimat3/ui/icons/rows-2';
import { iconX } from '@ultimat3/ui/icons/x';
import { createEffect, createMemo, createSignal, onCleanup, Show, untrack } from 'solid-js';
import { useCloser } from '../nav/closer';
import { useNav } from '../nav/nav';
import { shellBy, useOpener } from '../nav/new-terminal';
import { shortcutOf } from '../nav/shortcut-of';
import { hearKeys } from '../nav/shortcuts';
import { toSidebar } from '../nav/walk';
import { Button, IconButton } from '../parts/button';
import type { KeyOf } from '../parts/keys-of';
import { createMedia, ROOMY } from '../parts/media';
import { terminalName } from '../parts/state';
import { type TabItem, Tabs } from '../parts/tabs';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { namer, type PaneId } from './desk';
import styles from './desk.module.scss';
import { createDesk } from './desk-state';
import { EarlyKeys } from './early-keys';
import { Panes } from './panes';
import { panesOf, type Side, type Way } from './split';
import { useDesks } from './splits';
import { Terminal } from './terminal';

export interface DeskHandle {
  /** Brings a pane to the front. */
  enter(pane: PaneId): void;
}

export interface DeskProps {
  /** The task, or the server, whose page this is. */
  readonly of: DeckId;
  /** The task, where there is one: `agent` and `term` are views of it. */
  readonly task?: DeckId | undefined;
  readonly panes: readonly PaneId[];
  /** The one the address names. */
  readonly asked: PaneId;
  readonly onGo: (pane: PaneId) => void;
  /** The last one went. */
  readonly onEmpty: () => void;
  readonly agent?: ((desk: DeskHandle) => JSX.Element) | undefined;
}

export function Desk(props: DeskProps): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  const t = useT();
  const toast = useToast();
  const closer = useCloser();
  const desks = useDesks();
  const roomy = createMedia(ROOMY);
  let root: HTMLElement | undefined;

  const sessionOf = (pane: PaneId): DeckId =>
    pane === 'agent' || pane === 'term' ? (props.task ?? pane) : pane;
  /** Of one that broke the relay says nothing any more. */
  const last = new Map<DeckId, NonNullable<ReturnType<typeof deck.session>>>();
  const known = (pane: PaneId) => {
    const session = deck.session(sessionOf(pane));
    if (session !== undefined) last.set(session.id, session);
    return session ?? last.get(sessionOf(pane));
  };

  const desk = createDesk({
    of: untrack(() => props.of),
    listed: () => props.panes,
    asked: () => props.asked,
    go: (pane) => props.onGo(pane),
    empty: () => props.onEmpty(),
    start: async (like) => {
      const session = untrack(() => known(like));
      const input =
        session === undefined
          ? { box: props.of, dir: '~', kind: 'shell' as const }
          : shellBy(session);
      return (await deck.call(input.box, 'session.start', input)).id;
    },
    typed: (fresh, made) => {
      if (made === undefined) opener.early.drop(fresh);
      else opener.early.moved(fresh, made);
    },
    end: closer.end,
    fail: (error) => toast.fail(error),
    store: () => desks,
  });

  const numbered = namer();
  const names = createMemo((): ReadonlyMap<PaneId, string> => {
    const panes = desk.tabs().flatMap(panesOf);
    const home = props.task === undefined ? undefined : deck.session(props.task)?.dir;
    const shells = panes.map((id) => {
      const session = known(id);
      if (id === 'agent') return { id, base: t('term.tabs.agent') };
      if (id === 'term') return { id, base: t('deck.terminal') };
      if (session === undefined) return { id, base: t('term.tabs.shell') };
      // Where the task itself works the folder says nothing.
      const isHome = session.dir === home && typeof session.runs !== 'string';
      return { id, base: isHome ? t('term.tabs.shell') : terminalName(session) };
    });
    const labels = numbered(shells);
    return new Map(shells.map(({ id }, at) => [id, labels[at] ?? '']));
  });
  const name = (pane: PaneId): string => names().get(pane) ?? '';

  /** The agent and lol's own terminal go with their task, and what is not there yet cannot go. */
  const closes = (pane: PaneId): boolean =>
    pane !== 'agent' && pane !== 'term' && !desk.isComing(pane);
  /** What the cross of a tab closes: of several panes the one that was used last. */
  const itemOf = (panes: readonly PaneId[], last: PaneId) => ({
    last,
    value: panes[0] ?? '',
    label: panes.map(name).join(' | '),
    ...(closes(last) ? { close: t('term.tabs.close', { name: name(last) }) } : {}),
  });
  /** On a narrow window each pane is a tab. */
  const items = createMemo((): readonly (TabItem<PaneId> & { readonly last: PaneId })[] => {
    const front = desk.front();
    return roomy()
      ? desk.tabs().map((tab) => {
          const panes = panesOf(tab);
          const isFront = front !== undefined && panes.includes(front);
          return itemOf(panes, isFront ? front : desk.lastIn(tab));
        })
      : desk
          .tabs()
          .flatMap(panesOf)
          .map((pane) => itemOf([pane], pane));
  });
  const chosen = (): PaneId => {
    const tab = desk.tab();
    return (roomy() && tab !== undefined ? panesOf(tab)[0] : desk.front()) ?? '';
  };
  /** Where the arrows are on their way along the tabs: its terminal leaves them the keys. */
  const [walked, setWalked] = createSignal<PaneId | undefined>();
  createEffect(desk.front, (pane) => {
    if (pane !== untrack(walked)) setWalked(undefined);
  });
  const enter = (value: PaneId): PaneId => {
    const tab = desk.tabs().find((each) => panesOf(each)[0] === value);
    const pane = roomy() && tab !== undefined ? desk.lastIn(tab) : value;
    desk.enter(pane);
    return pane;
  };
  const walk = (value: PaneId): void => void setWalked(enter(value));
  const choose = (value: PaneId): void => {
    const pane = enter(value);
    setWalked(undefined);
    // One that was in front already is not given them by itself. The agent's page has shortcuts of
    // one letter, and on a phone the keyboard would come up.
    if (pane !== 'agent' && !matchMedia('(pointer: coarse)').matches) keys.get(pane)?.();
  };

  const shellOf = (pane: DeckId) => ({
    theirs: known(pane)?.external === true,
    left: () => void desk.close(pane),
    broke: () => desk.broke(pane),
    anew: () => void desk.anew(pane),
    told: () => closer.told(pane),
  });
  const box = createMemo(() =>
    props.task === undefined ? props.of : deck.session(props.task)?.box,
  );
  // Looked at, a server says every other second what runs, and not twice a minute.
  createEffect(box, (id) => (id === undefined ? undefined : deck.watch(id)));

  /** The shell in front that can be closed here. */
  const shell = createMemo((): DeckId | undefined => {
    const pane = desk.front();
    return pane !== undefined && closes(pane) ? pane : undefined;
  });
  const close = (pane: PaneId | undefined): void => {
    if (pane !== undefined) closer.close(pane, name(pane), () => desk.close(pane));
  };
  const closeLabel = (): string => {
    const pane = shell();
    return pane === undefined
      ? t('term.tabs.closeAction')
      : t('term.tabs.close', { name: name(pane) });
  };
  /** By the cross of a tab. */
  const closeTab = (value: PaneId): void =>
    close(items().find((item) => item.value === value)?.last);

  /** How each pane is given the keys. */
  const keys = new Map<PaneId, () => void>([
    ['agent', () => root?.querySelector<HTMLElement>('[data-pane="agent"] textarea')?.focus()],
  ]);
  /** While something lies over the page the keys are not to be had. */
  const top = createMemo(() =>
    closer.asks() === undefined && nav.sheet() === undefined ? desk.front() : undefined,
  );
  // The terminal that had them is gone, or what lay over the page, and nobody has them now.
  let had: PaneId | undefined;
  createEffect(top, (pane) => {
    if (pane === undefined) return;
    const before = had;
    had = pane;
    const active = document.activeElement;
    const nobody = active === null || active === document.body;
    if (!nobody || matchMedia('(pointer: coarse)').matches) return;
    // The agent's page also has shortcuts of one letter: it takes them only from a pane that went.
    if (pane !== 'agent' || (before !== undefined && before !== pane)) keys.get(pane)?.();
  });
  onCleanup(
    opener.serve(() => {
      const pane = untrack(desk.front);
      if (pane === undefined || pane === 'agent') return false;
      keys.get(pane)?.();
      return true;
    }),
  );
  // Before the terminal hears it.
  hearKeys((event) => {
    if (nav.sheet() !== undefined || closer.asks() !== undefined) return false;
    const shortcut = shortcutOf(event, true);
    switch (shortcut?.does) {
      case 'close':
        close(shell());
        return true;
      case 'split':
        if (roomy()) void desk.split(shortcut.way);
        return true;
      case 'files':
        return files();
      case 'file':
        return files(true);
      case 'grow':
        desk.grow(shortcut.by);
        return true;
      case 'move':
        return move(shortcut.to);
      default:
        return false;
    }
  });

  /**
   * To the pane on that side, and beyond the last one out of the terminals: each keeps Tab for its
   * shell. From out there any arrow leads back to the one in front.
   */
  const move = (to: Side): boolean => {
    const on = document.activeElement;
    const isOut = on !== null && on !== document.body && on.closest('[data-pane]') === null;
    const pane = isOut ? desk.front() : desk.move(to);
    if (pane !== undefined) {
      keys.get(pane)?.();
      return true;
    }
    // What is written to lol has these keys of its own, and is left with Tab.
    if (desk.front() === 'agent') return false;
    if (to === 'left') return toSidebar();
    if (to === 'up')
      root?.querySelector<HTMLElement>('[role="tab"][aria-selected="true"]')?.focus();
    return to === 'up';
  };

  /** Of the folder the one in front is in; answers whether there is one. */
  const files = (find = false): boolean => {
    const session = known(desk.front() ?? 'agent');
    if (session === undefined) return false;
    nav.open({ name: 'files', box: session.box, of: session.id, dir: session.dir, find });
    return true;
  };

  const Split = (one: {
    readonly way: Way;
    readonly icon: IconGlyph;
    readonly keys: KeyOf;
    readonly label: string;
  }): JSX.Element => (
    <IconButton
      small
      icon={one.icon}
      label={one.label}
      keys={one.keys}
      disabled={desk.busy()}
      onClick={() => void desk.split(one.way)}
    />
  );

  return (
    <div
      class={styles.desk}
      ref={(el) => {
        root = el;
      }}
    >
      <div class={styles.strip}>
        <Tabs
          label={t('term.tabs.label')}
          value={chosen()}
          items={items()}
          onChange={choose}
          onWalk={walk}
          onClose={closeTab}
        />
        <IconButton
          small
          icon={iconPlus}
          label={t('deck.newTerminal')}
          keys="newTerminal"
          disabled={opener.opening() !== undefined}
          onClick={() => opener.open()}
        />
        <span class={styles.tools}>
          <Button
            small
            kind="quiet"
            icon={iconFolder}
            title={t('deck.files.title')}
            keys="files"
            onClick={() => files()}
          >
            {t('deck.files.title')}
          </Button>
          <Show when={roomy()}>
            <Split way="row" icon={iconColumns2} keys="splitRight" label={t('term.panes.right')} />
            <Split way="column" icon={iconRows2} keys="splitDown" label={t('term.panes.down')} />
          </Show>
          {/* On a narrow window each pane is a tab, with a cross of its own. */}
          <Show when={roomy()}>
            <IconButton
              small
              icon={iconX}
              label={closeLabel()}
              keys="closePane"
              // Where nothing can be closed it stays: the others would move from tab to tab.
              disabled={shell() === undefined}
              onClick={() => close(shell())}
            />
          </Show>
        </span>
      </div>
      <Panes
        desk={desk}
        single={!roomy()}
        label={items().find((item) => item.value === chosen())?.label ?? ''}
        name={name}
      >
        {(pane, is) => {
          const takesKeys = (): boolean => is.focused() && walked() !== pane;
          return pane === 'agent' ? (
            untrack(() => props.agent?.({ enter: desk.enter }))
          ) : (
            <Show
              when={!desk.isComing(pane)}
              fallback={
                <div class={styles.coming}>
                  <Show when={takesKeys()}>
                    <EarlyKeys
                      early={opener.early}
                      place={pane}
                      onKeys={(focus) => keys.set(pane, focus)}
                    />
                  </Show>
                  {t('term.opening')}
                </div>
              }
            >
              <Terminal
                session={sessionOf(pane)}
                shown={is.shown()}
                focused={takesKeys()}
                early={opener.early}
                onKeys={(focus) => keys.set(pane, focus)}
                shell={pane === 'term' ? undefined : shellOf(pane)}
              />
            </Show>
          );
        }}
      </Panes>
    </div>
  );
}
