// A terminal on a session, filling what holds it. It stays as it is while it is not seen.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { createEffect, createMemo, createSignal, Match, onCleanup, Show, Switch } from 'solid-js';
import { Button } from '../parts/button';
import { Keys } from '../parts/keys';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import { quiet } from '../store/relay';
import type { DeckId } from '../store/types';
import { type Attached, type AttachState, attach, KILLED } from './attach';
import { browserHost, later, onHand, onReturn, onTheme } from './browser-host';
import type { Early } from './early';
import { EarlyKeys } from './early-keys';
import { chosenFont, keepFont } from './font';
import { KeyBar } from './key-bar';
import { onCovered } from './keyboard';
import { nextSticky, type Sticky, spent, withCtrl } from './keys';
import { openScreen, type Screen } from './screen';
import styles from './terminal.module.scss';
import { useXterm } from './xterm-source';

export interface TerminalProps {
  readonly session: DeckId;
  readonly shown: boolean;
  /** It has the keys: one of those that are shown. */
  readonly focused: boolean;
  /** What was typed for it before it was there. */
  readonly early: Early;
  /** How this one is given the keys, once it can take them. */
  readonly onKeys: (focus: () => void) => void;
  /** What becomes of a shell that is over. Unset for lol's own terminal, which is opened again. */
  readonly shell?:
    | {
        /** Somebody left it, or has read why it broke. */
        readonly left: () => void;
        /** It ended with an error and stays to be read. */
        readonly broke: () => void;
        /** One in its place, in the same folder. */
        readonly anew: () => void;
        /** A line went to it: something may run in it by now. */
        readonly told: () => void;
      }
    | undefined;
}

/** While a window is dragged or a keyboard opens the size changes with every frame. */
const SIZE_MS = 90;
const SAID_MS = 1600;

type Note = 'copied' | 'refused' | null;

/** The server has no such shell any more; for any other reason the same one is opened again. */
const GONE: ReadonlySet<string> = new Set(['not_found', 'not_running']);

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

  const became = (next: AttachState): void => {
    if (next.at === 'left' && props.shell !== undefined) {
      props.shell.left();
      return;
    }
    setState(next.at === 'left' ? { at: 'ended', why: null, code: null } : next);
    if (next.at === 'ended') props.shell?.broke();
  };
  const failed = (error: unknown): void => {
    setState({ at: 'ended', why: problemOf(error), code: null });
  };

  const give = (text: string): void => {
    if (/[\r\n]/.test(text)) props.shell?.told();
    attached?.type(text);
  };
  const typed = (text: string): void => {
    const { at } = state();
    if (at === 'lost' || at === 'ended') {
      if (text === '\r') again();
      return;
    }
    const held = sticky();
    give(held === 'off' ? text : withCtrl(text));
    if (held !== 'off' && text.length === 1) setSticky(spent(held));
  };

  const begin = async (place: HTMLElement, frame: HTMLElement): Promise<void> => {
    const xterm = await load();
    if (gone) return;
    const host = browserHost(place, copy);
    const terminal = attach({
      open: (size, sink) => deck.terminal(props.session, size, sink),
      paper: { write: (bytes, drawn) => paper.write(bytes, drawn), wipe: () => paper.wipe() },
      onState: became,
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
        if (props.shown) terminal.claim();
      }),
      onHand(frame, () => terminal.here()),
      onCovered(frame, visualViewport, (pixels) => {
        frame.style.setProperty('--term-covered', `${pixels}px`);
      }),
      () => terminal.dispose(),
      () => paper.dispose(),
    );
    terminal.way(online());
    give(props.early.take(props.session));
    setScreen(paper);
    props.onKeys(() => paper.focus());
  };

  // Each as a memo: an effect runs again when what it reads is told anew, also when it is the same,
  // and a line that is dragged would give the terminal the keys and its size at every pixel.
  const shown = createMemo(() => props.shown);
  const lives = createMemo(() => shown() && state().at !== 'ended');
  const taking = createMemo(() => (shown() && props.focused ? screen() : null));

  // xterm comes when a terminal is looked at for the first time, not before.
  createEffect(shown, (shown) => {
    if (!shown || begun || el === undefined || root === undefined) return;
    begun = true;
    begin(el, root).catch(failed);
  });
  createEffect(
    () => ({ paper: screen(), on: lives() }),
    ({ paper, on }) => {
      if (paper === null) return;
      // The card before the size: with it a letter is whole pixels wide, and another number of them
      // fits. Opened in the wrong one, a terminal is drawn twice.
      paper.show(on);
      // What is over is not drawn anew: its last picture stays without the graphics card.
      if (!on) return;
      paper.fit(font);
      attached?.claim();
    },
  );
  // On a phone the keyboard would come up over what one wants to read.
  createEffect(taking, (paper) => {
    if (!hand) paper?.focus();
  });
  createEffect(online, (way) => attached?.way(way));
  onCleanup(() => {
    gone = true;
    unsay();
    for (const each of undo) each();
  });

  const why = (): string => {
    const now = state();
    if (now.at !== 'ended') return '';
    if (now.why !== null) return now.why.message;
    if (now.code === KILLED) return t('term.killed');
    return now.code === null ? t('term.ended') : t('term.endedCode', { code: now.code });
  };
  const fix = (): string | undefined => {
    const now = state();
    return now.at === 'ended' ? now.why?.fix : undefined;
  };
  const isGone = (): boolean => {
    const now = state();
    return (
      props.shell !== undefined &&
      now.at === 'ended' &&
      (now.code !== null || GONE.has(now.why?.code ?? ''))
    );
  };
  /** What lies between here and the server is tried now, not at the end of its pause. */
  const wake = (): void => {
    const relay = deck.relayOf(props.session);
    const box = deck.session(props.session)?.box;
    if (relay?.state() === 'lost') relay.retry();
    else if (box !== undefined && deck.box(box)?.state === 'offline') {
      void deck.call(box, 'box.reconnect', { box }).catch(quiet);
    }
  };
  const again = (): void => {
    if (isGone()) {
      props.shell?.anew();
      return;
    }
    if (state().at === 'lost') wake();
    // xterm itself did not come: everything from the start.
    if (attached === null && el !== undefined && root !== undefined) {
      setState({ at: 'opening' });
      begin(el, root).catch(failed);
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
      <Show when={props.shown && props.focused && screen() === null && state().at === 'opening'}>
        <EarlyKeys early={props.early} place={props.session} />
      </Show>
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
          <Show when={isGone()}>
            <Button kind="quiet" onClick={() => props.shell?.left()}>
              {t('deck.close')}
            </Button>
          </Show>
          <Button onClick={again}>
            {isGone() ? t('term.anew') : t('term.again')} <Keys combo="enter" />
          </Button>
        </div>
      </Show>
    </div>
  );
}
