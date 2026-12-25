// A terminal on a session, filling what holds it. It stays as it is while another tab is in
// front: `active` says which one is seen.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { createEffect, createMemo, createSignal, Match, onCleanup, Show, Switch } from 'solid-js';
import { Button } from '../parts/button';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { type Attached, type AttachState, attach } from './attach';
import { browserHost, later, onHand, onReturn, onTheme } from './browser-host';
import { chosenFont, keepFont } from './font';
import { KeyBar } from './key-bar';
import { onCovered } from './keyboard';
import { nextSticky, type Sticky, spent, withCtrl } from './keys';
import { openScreen, type Screen } from './screen';
import styles from './terminal.module.scss';
import { useXterm } from './xterm-source';

export interface TerminalProps {
  readonly session: DeckId;
  /** The tab in front. */
  readonly active: boolean;
}

/** While a window is dragged or a keyboard opens the size changes with every frame. */
const SIZE_MS = 90;
const SAID_MS = 1600;

type Note = 'copied' | 'refused' | null;

export function Terminal(props: TerminalProps): JSX.Element {
  const deck = useDeck();
  const t = useT();
  const load = useXterm();
  const hand = matchMedia('(pointer: coarse)').matches;
  const [state, setState] = createSignal<AttachState>({ at: 'opening' });
  const [sticky, setSticky] = createSignal<Sticky>('off');
  const [note, setNote] = createSignal<Note>(null);
  const [screen, setScreen] = createSignal<Screen | null>(null);
  let root: HTMLElement | undefined;
  let el: HTMLElement | undefined;
  let attached: Attached | null = null;
  let begun = false;
  let gone = false;
  let font = chosenFont(localStorage);
  const undo: (() => void)[] = [];

  let unsay = (): void => {};
  const say = (next: Note): void => {
    unsay();
    setNote(next);
    unsay = later(() => setNote(null), SAID_MS);
  };
  const copy = (text: string): void => {
    navigator.clipboard.writeText(text).then(
      () => say('copied'),
      () => say('refused'),
    );
  };
  const paste = (): void => {
    navigator.clipboard.readText().then(
      (text) => screen()?.paste(text),
      () => say('refused'),
    );
  };

  const online = createMemo((): boolean => {
    const box = deck.session(props.session)?.box;
    return (
      deck.relayOf(props.session)?.state() === 'online' &&
      (box === undefined || deck.box(box)?.state !== 'offline')
    );
  });

  const typed = (text: string): void => {
    const held = sticky();
    attached?.type(held === 'off' ? text : withCtrl(text));
    if (held !== 'off' && text.length === 1) setSticky(spent(held));
  };

  const begin = async (place: HTMLElement, frame: HTMLElement): Promise<void> => {
    const xterm = await load();
    if (gone) return;
    const host = browserHost(place, copy);
    const terminal = attach({
      open: (size, sink) => deck.terminal(props.session, size, sink),
      paper: { write: (bytes, drawn) => paper.write(bytes, drawn), wipe: () => paper.wipe() },
      onState: setState,
      later,
    });
    const paper = openScreen({
      el: place,
      xterm,
      host,
      onInput: typed,
      onSize: (size) => terminal.size(size),
      onFont: (size) => {
        font = size;
        keepFont(localStorage, size);
        paper.fit(font);
      },
    });
    attached = terminal;
    let unfit = (): void => {};
    const sizes = new ResizeObserver(() => {
      unfit();
      unfit = later(() => paper.fit(font), SIZE_MS);
    });
    sizes.observe(place);
    undo.push(
      () => unfit(),
      () => sizes.disconnect(),
      onTheme(() => paper.restyle()),
      onReturn(() => {
        if (props.active) terminal.claim();
      }),
      onHand(frame, () => terminal.here()),
      onCovered(frame, visualViewport, (pixels) => {
        frame.style.setProperty('--term-covered', `${pixels}px`);
      }),
      () => terminal.dispose(),
      () => paper.dispose(),
    );
    terminal.way(online());
    setScreen(paper);
  };

  // xterm comes when a terminal is looked at for the first time, not before.
  createEffect(
    () => props.active,
    (active) => {
      if (!active || begun || el === undefined || root === undefined) return;
      begun = true;
      begin(el, root).catch((error: unknown) => setState({ at: 'ended', why: problemOf(error) }));
    },
  );
  createEffect(
    () => ({ paper: screen(), active: props.active }),
    ({ paper, active }) => {
      if (paper === null) return;
      paper.show(active);
      if (!active) return;
      paper.fit(font);
      attached?.claim();
      // On a phone the keyboard would come up over what one wants to read.
      if (!hand) paper.focus();
    },
  );
  createEffect(online, (way) => attached?.way(way));
  onCleanup(() => {
    gone = true;
    unsay();
    for (const each of undo) each();
  });

  const why = (): string => {
    const now = state();
    return now.at === 'ended' && now.why !== null ? now.why.message : t('term.ended');
  };
  const fix = (): string | undefined => {
    const now = state();
    return now.at === 'ended' ? now.why?.fix : undefined;
  };
  const again = (): void => {
    // xterm itself did not come: everything from the start.
    if (attached === null && el !== undefined && root !== undefined) {
      setState({ at: 'opening' });
      begin(el, root).catch((error: unknown) => setState({ at: 'ended', why: problemOf(error) }));
    } else attached?.again();
    if (!hand) screen()?.focus();
  };

  return (
    <div
      class={styles.terminal}
      ref={(node) => {
        root = node;
      }}
      data-state={state().at}
    >
      <div
        class={
          [
            styles.screen,
            { [styles.away ?? '']: state().at === 'lost' || state().at === 'ended' },
          ] as string[]
        }
        ref={(node) => {
          el = node;
        }}
      />
      <div role="status">
        <Switch>
          <Match when={note() !== null}>
            <span class={styles.note}>
              <Show when={note() === 'copied'}>
                <Icon glyph={iconCheck} />
              </Show>
              {note() === 'copied' ? t('term.copied') : t('term.clipboardRefused')}
            </span>
          </Match>
          <Match when={state().at === 'lost'}>
            <span class={[styles.note, styles.late] as string[]}>{t('term.lost')}</span>
          </Match>
          <Match when={state().at === 'opening'}>
            <span class={[styles.note, styles.late] as string[]}>{t('term.opening')}</span>
          </Match>
        </Switch>
      </div>
      <Show
        when={state().at === 'ended'}
        fallback={
          <Show when={hand}>
            <KeyBar
              sticky={sticky()}
              onSticky={() => setSticky(nextSticky)}
              onKey={(key) => {
                screen()?.press(key, sticky() !== 'off');
                setSticky(spent);
              }}
              onType={(text) => screen()?.type(text)}
              onPaste={paste}
            />
          </Show>
        }
      >
        <div class={styles.over} role="alert">
          <p class={styles.why}>
            {why()} <Show when={fix()}>{(text) => <span class={styles.fix}>{text()}</span>}</Show>
          </p>
          <Button onClick={again}>{t('term.again')}</Button>
        </div>
      </Show>
    </div>
  );
}
