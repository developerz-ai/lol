// The views of a session: the agent, the same lol as a terminal, shells opened beside it. A panel
// stays once it was opened, so going back and forth costs nothing and loses nothing.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { Button, IconButton } from '../parts/button';
import { Confirm } from '../parts/sheet';
import { type TabItem, Tabs } from '../parts/tabs';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { afterClosing, shellNumbers, type TabId, tabOf } from './tab-list';
import styles from './tabs.module.scss';
import { Terminal } from './terminal';

/** For what is inside the agent's view. */
export interface TabsHandle {
  /** Brings the terminal to the front. */
  terminal(): void;
}

export interface SessionTabsProps {
  readonly session: DeckId;
  /** Unset for a shell, which is a terminal and nothing else. */
  readonly agent?: ((tabs: TabsHandle) => JSX.Element) | undefined;
}

export function SessionTabs(props: SessionTabsProps): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const t = useT();
  const toast = useToast();
  const [busy, setBusy] = createSignal(false);
  /** The shell somebody wants to close: what runs in it ends. */
  const [closing, setClosing] = createSignal<DeckId | undefined>();
  const numbers = shellNumbers();

  const withAgent = (): boolean => props.agent !== undefined;
  const shells = createMemo((): readonly DeckId[] =>
    withAgent() ? deck.beside(props.session) : [],
  );
  /** What the address says; the shell may be gone. */
  const asked = (): string | undefined => {
    const place = nav.place();
    return place.at === 'session' && place.session === props.session ? place.tab : undefined;
  };
  const tab = createMemo((): TabId => tabOf(asked(), shells(), withAgent()));
  /** Every tab that was in front once, and still is there. */
  const opened = createMemo((before: ReadonlySet<TabId> = new Set()): ReadonlySet<TabId> => {
    const there = new Set<TabId>(['agent', 'term', ...shells()]);
    return new Set([...before, tab()].filter((each) => there.has(each)));
  });
  const terminals = createMemo((): readonly DeckId[] =>
    [...opened()].filter((each) => each !== 'agent'),
  );

  // Going back leaves the task, not the tab.
  const go = (next: TabId): void =>
    nav.go({ at: 'session', session: props.session, tab: next }, { replace: true });

  const names = createMemo((): readonly string[] =>
    numbers(shells()).map((number) =>
      number === 1 ? t('term.tabs.shell') : t('term.tabs.shellNumber', { number }),
    ),
  );
  const items = (): readonly TabItem<TabId>[] => [
    { value: 'agent', label: t('term.tabs.agent') },
    { value: 'term', label: t('term.tabs.terminal') },
    ...shells().map((id, index) => ({ value: id, label: names()[index] ?? '' })),
  ];
  const shellInFront = (): DeckId | undefined => shells().find((id) => id === tab());
  const nameInFront = (): string => items().find((item) => item.value === tab())?.label ?? '';

  const open = async (): Promise<void> => {
    const session = deck.session(props.session);
    if (session === undefined || busy()) return;
    setBusy(true);
    try {
      const shell = await deck.call(props.session, 'session.start', {
        box: session.box,
        dir: session.dir,
        kind: 'shell',
        beside: props.session,
      });
      go(shell.id);
    } catch (error) {
      toast.fail(error);
    } finally {
      setBusy(false);
    }
  };
  const close = async (shell: DeckId): Promise<void> => {
    const next = afterClosing(shell, shells());
    await deck.call(shell, 'session.close', { session: shell });
    // By the address: the shell itself may be off the list before the answer is here.
    if (asked() === shell) go(next);
  };

  return (
    <div class={styles.page}>
      <Show when={withAgent()}>
        <div class={styles.strip}>
          <Tabs label={t('term.tabs.label')} value={tab()} items={items()} onChange={go} />
          <IconButton
            small
            icon={iconPlus}
            label={t('term.tabs.open')}
            disabled={busy()}
            onClick={() => void open()}
          />
          <Show when={shellInFront()}>
            {(shell) => (
              <span class={styles.end}>
                <Button small kind="quiet" onClick={() => setClosing(shell())}>
                  {t('term.tabs.close', { name: nameInFront() })}
                </Button>
              </span>
            )}
          </Show>
          <Show when={closing()}>
            {(shell) => (
              <Confirm
                title={t('term.tabs.closeTitle')}
                action={t('term.tabs.closeAction')}
                onConfirm={() => close(shell())}
                onClose={() => setClosing(undefined)}
              >
                {t('session.close.shell')}
              </Confirm>
            )}
          </Show>
        </div>
      </Show>
      <div class={styles.panels}>
        <Show when={props.agent}>
          {(agent) => (
            <div
              class={styles.panel}
              role="tabpanel"
              aria-label={t('term.tabs.agent')}
              hidden={tab() !== 'agent'}
            >
              {agent()({ terminal: () => go('term') })}
            </div>
          )}
        </Show>
        <For each={terminals()}>
          {(id) => (
            <div
              class={styles.panel}
              role="tabpanel"
              aria-label={items().find((item) => item.value === id)?.label}
              hidden={tab() !== id}
            >
              <Terminal session={id === 'term' ? props.session : id} active={tab() === id} />
            </div>
          )}
        </For>
      </div>
    </div>
  );
}
