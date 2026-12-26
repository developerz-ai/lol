// What a page shows of its terminals: the tabs, the panes of the one in front, and the buttons and
// keys that split, close and walk them. A task's page has the agent among them.

import type { JSX } from '@solidjs/web';
import { iconColumns2 } from '@ultimat3/ui/icons/columns-2';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconRows2 } from '@ultimat3/ui/icons/rows-2';
import { iconX } from '@ultimat3/ui/icons/x';
import {
  createEffect,
  createMemo,
  createSignal,
  onCleanup,
  onSettled,
  Show,
  untrack,
} from 'solid-js';
import { useNav } from '../nav/nav';
import { shellBy, useOpener } from '../nav/new-terminal';
import { type PaneShortcut, shortcutOf } from '../nav/shortcut-of';
import { IconButton } from '../parts/button';
import { createMedia, ROOMY } from '../parts/media';
import { Confirm } from '../parts/sheet';
import { terminalName } from '../parts/state';
import { type TabItem, Tabs } from '../parts/tabs';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { namer, type PaneId } from './desk';
import styles from './desk.module.scss';
import { createDesk } from './desk-state';
import { EarlyKeys } from './early-keys';
import { Panes } from './panes';
import { panesOf } from './split';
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
  const roomy = createMedia(ROOMY);
  let root: HTMLElement | undefined;
  /** The shell somebody wants to close: a program runs in it. */
  const [closing, setClosing] = createSignal<DeckId | undefined>();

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
    start: async (like, fresh) => {
      const session = untrack(() => known(like));
      const input =
        session === undefined
          ? { box: props.of, dir: '~', kind: 'shell' as const }
          : shellBy(session);
      try {
        const { id } = await deck.call(input.box, 'session.start', input);
        opener.early.moved(fresh, id);
        return id;
      } catch (error) {
        opener.early.drop(fresh);
        throw error;
      }
    },
    end: (pane) =>
      deck.call(pane, 'session.close', { session: pane }).catch((error: unknown) => {
        // The relay was quicker, or another page: it is over, and that was all that was wanted.
        if (problemOf(error).code !== 'not_found') throw error;
      }),
    fail: (error) => toast.fail(error),
    store: () => localStorage,
  });

  const numbered = namer();
  const names = createMemo((): ReadonlyMap<PaneId, string> => {
    const panes = desk.tabs().flatMap(panesOf);
    const home = props.task === undefined ? undefined : deck.session(props.task)?.dir;
    const shells = panes.map((id) => {
      const session = known(id);
      if (id === 'agent') return { id, base: t('term.tabs.agent') };
      if (id === 'term') return { id, base: t('term.tabs.terminal') };
      if (session === undefined) return { id, base: t('term.tabs.shell') };
      // Where the task itself works the folder says nothing.
      const isHome = session.dir === home && typeof session.runs !== 'string';
      return { id, base: isHome ? t('term.tabs.shell') : terminalName(session) };
    });
    const labels = numbered(shells);
    return new Map(shells.map(({ id }, at) => [id, labels[at] ?? '']));
  });
  const name = (pane: PaneId): string => names().get(pane) ?? '';

  /** On a narrow window each pane is a tab. */
  const items = createMemo((): readonly TabItem<PaneId>[] =>
    roomy()
      ? desk.tabs().map((tab) => ({
          value: panesOf(tab)[0] ?? '',
          label: panesOf(tab).map(name).join(' | '),
        }))
      : desk
          .tabs()
          .flatMap(panesOf)
          .map((pane) => ({ value: pane, label: name(pane) })),
  );
  const chosen = (): PaneId => {
    const tab = desk.tab();
    return (roomy() && tab !== undefined ? panesOf(tab)[0] : desk.front()) ?? '';
  };
  const choose = (value: PaneId): void => {
    const tab = desk.tabs().find((each) => panesOf(each)[0] === value);
    desk.enter(roomy() && tab !== undefined ? desk.lastIn(tab) : value);
  };

  /** How often the server was looked at, and after which look one knows what a line started. */
  let looks = 0;
  const sureAt = new Map<DeckId, number>();
  const shellOf = (pane: DeckId) => ({
    left: () => desk.close(pane),
    broke: () => desk.broke(pane),
    anew: () => void desk.anew(pane),
    // The next look may have begun before the line went there.
    told: () => void sureAt.set(pane, looks + 2),
  });
  const box = createMemo(() =>
    props.task === undefined ? props.of : deck.session(props.task)?.box,
  );
  // Looked at, a server says every other second what runs, and not twice a minute.
  createEffect(box, (id) => (id === undefined ? undefined : deck.watch(id)));
  const lookedAt = createMemo(() => deck.vitals(box() ?? '')?.at);
  createEffect(lookedAt, () => {
    looks += 1;
  });

  /** The shell in front that can be closed here. */
  const shell = createMemo((): DeckId | undefined => {
    const pane = desk.front();
    if (pane === undefined || pane === 'agent' || pane === 'term' || desk.isComing(pane)) {
      return undefined;
    }
    return known(pane)?.external === true ? undefined : pane;
  });
  const close = (): void => {
    const pane = shell();
    if (pane === undefined) return;
    // At its prompt, or gone already: nothing is lost.
    const session = deck.session(pane);
    const idle = session?.runs === null && looks >= (sureAt.get(pane) ?? 0);
    if (session === undefined || idle || session.state === 'ended') {
      desk.close(pane);
    } else setClosing(pane);
  };

  /** A terminal takes the keys itself when it comes to the front; the agent's line is given them. */
  const toAgent = (pane: PaneId | undefined): void => {
    if (pane === 'agent') {
      root?.querySelector<HTMLElement>('[data-pane="agent"] textarea')?.focus();
    }
  };
  const keys = new Map<PaneId, () => void>();
  /** While something lies over the page the keys are not to be had. */
  const top = createMemo(() =>
    closing() === undefined && nav.sheet() === undefined ? desk.front() : undefined,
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
    if (pane !== 'agent') keys.get(pane)?.();
    // Its page also has shortcuts of one letter: it takes the keys only from a pane that went.
    else if (before !== undefined && before !== pane) toAgent(pane);
  });
  onCleanup(
    opener.serve(() => {
      const pane = untrack(desk.front);
      if (pane === undefined || pane === 'agent') return false;
      keys.get(pane)?.();
      return true;
    }),
  );
  const does = (shortcut: PaneShortcut): void => {
    if (shortcut.does === 'close') close();
    else if (shortcut.does === 'split') {
      if (roomy()) void desk.split(shortcut.way);
    } else if (shortcut.does === 'grow') desk.grow(shortcut.by);
    else toAgent(desk.move(shortcut.to));
  };
  onSettled(() => {
    const press = (event: KeyboardEvent): void => {
      if (nav.sheet() !== undefined || closing() !== undefined) return;
      const shortcut = shortcutOf(event, true);
      if (
        shortcut?.does !== 'close' &&
        shortcut?.does !== 'split' &&
        shortcut?.does !== 'grow' &&
        shortcut?.does !== 'move'
      ) {
        return;
      }
      event.preventDefault();
      event.stopPropagation();
      does(shortcut);
    };
    // Before the terminal hears it.
    window.addEventListener('keydown', press, { capture: true });
    return () => window.removeEventListener('keydown', press, { capture: true });
  });

  return (
    <div
      class={styles.desk}
      ref={(el) => {
        root = el;
      }}
    >
      <div class={styles.strip}>
        <Tabs label={t('term.tabs.label')} value={chosen()} items={items()} onChange={choose} />
        <IconButton
          small
          icon={iconPlus}
          label={t('deck.newTerminal')}
          keys="alt+shift+t"
          disabled={opener.opening() !== undefined}
          onClick={() => opener.open()}
        />
        <span class={styles.tools}>
          <Show when={roomy()}>
            <IconButton
              small
              icon={iconColumns2}
              label={t('term.panes.right')}
              keys="alt+shift+r"
              disabled={desk.busy()}
              onClick={() => void desk.split('row')}
            />
            <IconButton
              small
              icon={iconRows2}
              label={t('term.panes.down')}
              keys="alt+shift+d"
              disabled={desk.busy()}
              onClick={() => void desk.split('column')}
            />
          </Show>
          <Show when={shell()}>
            {(pane) => (
              <IconButton
                small
                icon={iconX}
                label={t('term.tabs.close', { name: name(pane()) })}
                keys="alt+shift+x"
                onClick={close}
              />
            )}
          </Show>
        </span>
      </div>
      <Panes
        desk={desk}
        single={!roomy()}
        label={items().find((item) => item.value === chosen())?.label ?? ''}
        name={name}
      >
        {(pane, is) =>
          pane === 'agent' ? (
            untrack(() => props.agent?.({ enter: desk.enter }))
          ) : (
            <Show
              when={!desk.isComing(pane)}
              fallback={
                <div class={styles.coming}>
                  <Show when={is.focused()}>
                    <EarlyKeys early={opener.early} place={pane} />
                  </Show>
                  {t('term.opening')}
                </div>
              }
            >
              <Terminal
                session={sessionOf(pane)}
                shown={is.shown()}
                focused={is.focused()}
                early={opener.early}
                onKeys={(focus) => keys.set(pane, focus)}
                shell={pane === 'term' ? undefined : shellOf(pane)}
              />
            </Show>
          )
        }
      </Panes>
      <Show when={closing()}>
        {(pane) => (
          <Confirm
            title={t('term.tabs.closeTitle', { name: name(pane()) })}
            action={t('term.tabs.closeAction')}
            onConfirm={async () => desk.close(pane())}
            onClose={() => setClosing(undefined)}
          >
            {t('session.close.shell')}
          </Confirm>
        )}
      </Show>
    </div>
  );
}
