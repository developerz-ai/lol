// Anywhere in a few letters: tasks, servers, folders on them, and what can be done.
// Ours: the kit's `CommandPalette` does not tell a screen reader which row is picked, leaves the page
// behind it in reach of the keyboard, and a row of it has no room for the state of a task.

import type { JSX } from '@solidjs/web';
import { iconX } from '@ultimat3/ui/icons/x';
import {
  createEffect,
  createMemo,
  createSignal,
  createUniqueId,
  For,
  onSettled,
  Show,
} from 'solid-js';
import { IconButton } from '../parts/button';
import { Flag } from '../parts/flag';
import { Keys } from '../parts/keys';
import { comboOf, comboOfSession } from '../parts/keys-of';
import { SessionStateView } from '../parts/session-state';
import { goalOf, terminalName } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { quiet } from '../store/relay';
import type { DeckId } from '../store/types';
import { find, type Target } from './find';
import { useNav } from './nav';
import { placeOfShell, useOpener } from './new-terminal';
import { startHere } from './start-here';
import styles from './switcher.module.scss';

interface Folder {
  readonly box: DeckId;
  readonly path: string;
  readonly name: string;
}

export function Switcher(props: {
  /** Only servers, for a new terminal on one of them. */
  readonly pick?: 'terminal' | undefined;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  const id = createUniqueId();
  const [typed, setTyped] = createSignal('');
  const [at, setAt] = createSignal(0);
  const [folders, setFolders] = createSignal<readonly Folder[]>([]);
  let dialog: HTMLDialogElement | undefined;
  let list: HTMLDivElement | undefined;

  onSettled(() => {
    dialog?.showModal();
    if (props.pick !== undefined) return;
    for (const box of deck.boxIds()) {
      if (deck.box(box)?.state !== 'online') continue;
      void deck
        .call(box, 'box.dirs', { box })
        .then((dirs) => {
          const found = dirs.map((dir) => ({ box, path: dir.path, name: dir.name }));
          setFolders((all) => [...all, ...found]);
        })
        // A server that does not answer has no folders to offer.
        .catch(quiet);
    }
  });

  const boxName = (box: DeckId): string => deck.box(box)?.name ?? '';
  const online = createMemo(() => deck.boxIds().filter((box) => deck.box(box)?.state === 'online'));
  const terminalOn = (box: DeckId, name: string, on: string): Target => ({
    id: `terminal ${box}`,
    kind: 'start',
    name,
    more: '',
    on,
    run: () => opener.open(box),
  });
  const action = (id: string, name: string, run: () => void): Target => ({
    id,
    kind: 'action',
    name,
    more: '',
    on: '',
    run,
  });
  /** What is on a server is what one knows it by, more than its name. */
  const worksOn = (box: DeckId): string => {
    const names = deck.sessionIds(box).map((one) => deck.session(one)?.name ?? '');
    return names.length === 0 ? t('deck.switch.free') : [...new Set(names)].join(', ');
  };
  const targets = createMemo((): readonly Target[] => {
    if (props.pick !== undefined) {
      return online().map((box) => ({
        ...terminalOn(box, boxName(box), ''),
        kind: 'box',
        country: deck.box(box)?.country,
        more: worksOn(box),
      }));
    }
    const sessions = new Set([
      ...deck.needs(),
      ...deck.sessionIds().flatMap((one) => [one, ...deck.beside(one)]),
    ]);
    return [
      ...[...sessions].flatMap((one): Target[] => {
        const session = deck.session(one);
        if (session === undefined) return [];
        const isShell = session.kind === 'shell';
        const name = isShell ? terminalName(session) : session.name;
        const also = isShell ? session.name : goalOf(session);
        return [
          {
            id: one,
            kind: 'session',
            name,
            more: also === null || also === name ? '' : also,
            on: boxName(session.box),
            keys: comboOfSession(deck.sessionIds().indexOf(one)),
            run: () => nav.go(isShell ? placeOfShell(session) : { at: 'session', session: one }),
          },
        ];
      }),
      ...deck.boxIds().map(
        (box): Target => ({
          id: box,
          kind: 'box',
          name: boxName(box),
          country: deck.box(box)?.country,
          more: deck.box(box)?.host ?? '',
          on: t('deck.switch.server'),
          run: () => nav.go({ at: 'box', box }),
        }),
      ),
      {
        ...action('new', t('deck.newTask'), () => nav.open(startHere(deck, nav.place()))),
        keys: comboOf('newTask'),
      },
      {
        ...action('terminal', t('deck.newTerminal'), () => opener.open()),
        keys: comboOf('newTerminal'),
      },
      action('add', t('deck.addServer'), () => nav.open({ name: 'add-box' })),
      action('settings', t('deck.nav.settings'), () => nav.go({ at: 'settings' })),
      ...online().flatMap((box) => [
        terminalOn(box, t('deck.newTerminal'), boxName(box)),
        {
          id: `task ${box}`,
          kind: 'start' as const,
          name: t('deck.newTask'),
          more: '',
          on: boxName(box),
          run: () => nav.open(startHere(deck, nav.place(), box)),
        },
      ]),
      ...folders().map(
        (dir): Target => ({
          id: `${dir.box}:${dir.path}`,
          kind: 'start',
          name: dir.name,
          more: t('deck.switch.folder'),
          on: boxName(dir.box),
          run: () => nav.open({ name: 'start', box: dir.box, dir: dir.path }),
        }),
      ),
    ];
  });
  const found = createMemo(() => find(targets(), typed()));
  const picked = (): number => Math.min(at(), found().length - 1);
  createEffect(picked, (row) => {
    list?.children[row]?.scrollIntoView?.({ block: 'nearest' });
  });

  const keys = (event: KeyboardEvent): void => {
    const step = { ArrowDown: 1, ArrowUp: -1 }[event.key];
    if (step !== undefined) {
      event.preventDefault();
      setAt((picked() + step + found().length) % Math.max(1, found().length));
    } else if (event.key === 'Enter' && !event.isComposing) {
      event.preventDefault();
      found()[picked()]?.run();
    }
  };
  return (
    // biome-ignore lint/a11y/useKeyWithClickEvents: Escape closes a dialog by itself
    <dialog
      ref={(el) => {
        dialog = el;
      }}
      class={styles.dialog}
      closedby="any"
      aria-label={t('deck.switch.open')}
      onClose={() => props.onClose()}
      onClick={(event) => {
        if (event.target === dialog) dialog?.close();
      }}
    >
      <div class={styles.head}>
        <input
          class={styles.input}
          type="search"
          role="combobox"
          aria-expanded="true"
          aria-controls={id}
          aria-activedescendant={found().length === 0 ? undefined : `${id}-${picked()}`}
          aria-label={t(props.pick === undefined ? 'deck.switch.open' : 'deck.switch.pick')}
          placeholder={t(props.pick === undefined ? 'deck.switch.placeholder' : 'deck.switch.pick')}
          autocomplete="off"
          autocapitalize="none"
          spellcheck="false"
          autofocus
          value={typed()}
          onInput={(event) => {
            setTyped(event.currentTarget.value);
            setAt(0);
          }}
          onKeyDown={keys}
        />
        <span class={styles.close}>
          <IconButton icon={iconX} label={t('deck.close')} onClick={() => dialog?.close()} />
        </span>
      </div>
      <div
        id={id}
        ref={(el) => {
          list = el;
        }}
        class={styles.list}
        role="listbox"
        aria-label={t('deck.switch.open')}
      >
        <For
          each={found()}
          keyed={(target) => target.id}
          fallback={<p class={styles.none}>{t('deck.switch.none', { typed: typed() })}</p>}
        >
          {(target, row) => (
            <button
              type="button"
              id={`${id}-${row()}`}
              role="option"
              tabindex={-1}
              class={styles.row}
              aria-selected={row() === picked() ? 'true' : 'false'}
              onPointerMove={() => setAt(row())}
              onClick={() => target().run()}
            >
              <span class={styles.name}>
                <Flag of={target().country} />
                {target().name}
              </span>
              <span class={styles.more}>{target().more}</span>
              <span class={styles.on}>{target().on}</span>
              <Show when={target().keys}>{(combo) => <Keys combo={combo()} />}</Show>
              <Show when={target().kind === 'session' ? deck.session(target().id) : undefined}>
                {(session) => (
                  <span class={styles.state}>
                    <SessionStateView session={session()} short />
                  </span>
                )}
              </Show>
            </button>
          )}
        </For>
      </div>
    </dialog>
  );
}
