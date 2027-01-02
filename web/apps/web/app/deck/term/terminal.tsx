// A terminal on a session, filling what holds it. It stays as it is while it is not seen, and a
// shell for a while also when its page is left (`pool.ts`).

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import {
  createEffect,
  createMemo,
  createSignal,
  Match,
  onCleanup,
  Show,
  Switch,
  untrack,
} from 'solid-js';
import { askLink } from '../nav/away-link';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { Keys } from '../parts/keys';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import { quiet } from '../store/relay';
import type { DeckId } from '../store/types';
import { type AttachState, KILLED } from './attach';
import { later, onHand, onReturn } from './browser-host';
import type { Early } from './early';
import { EarlyKeys } from './early-keys';
import { chosenFont, keepFont } from './font';
import { KeyBar } from './key-bar';
import { nextSticky, type Sticky, spent, withCtrl } from './keys';
import { type LiveTerminal, type Owner, openLive } from './live';
import { usePool } from './pool';
import type { Screen } from './screen';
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
        /** Not started from here: it goes on when somebody leaves it (Ctrl-B D), and is not closed. */
        readonly theirs: boolean;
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
/** The relay has as many open for this person as it may. */
const TOO_MANY = 'too_many';

export function Terminal(props: TerminalProps): JSX.Element {
  const deck = useDeck();
  const t = useT();
  const nav = useNav();
  const load = useXterm();
  const pool = usePool();
  const hand = matchMedia('(pointer: coarse)').matches;
  const session = untrack(() => props.session);
  let live: LiveTerminal | null = pool.take(session) ?? null;
  const [state, setState] = createSignal<AttachState>(live?.state() ?? { at: 'opening' });
  const [sticky, setSticky] = createSignal<Sticky>('off');
  const [note, setNote] = createSignal<Note>(null);
  const [screen, setScreen] = createSignal<Screen | null>(null);
  let root: HTMLElement | undefined;
  /** What xterm draws in: it goes along to the next page that shows this terminal. */
  const el = live?.el ?? document.createElement('div');
  const isShell = untrack(() => props.shell !== undefined);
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
    const box = deck.session(session)?.box;
    return (
      deck.relayOf(session)?.state() === 'online' &&
      (box === undefined || deck.box(box)?.state !== 'offline')
    );
  });

  const became = (next: AttachState): void => {
    if (next.at === 'left' && props.shell?.theirs === false) {
      props.shell.left();
      return;
    }
    // Those that nobody looks at make room.
    if (next.at === 'ended' && next.why?.code === TOO_MANY && pool.clear() > 0) {
      live?.attached.again();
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
    live?.attached.type(text);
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

  const owner: Owner = {
    became,
    typed,
    font: (size) => {
      font = size;
      keepFont(localStorage, size);
      screen()?.fit(font);
    },
    copy,
    visit: (link) => void askLink(nav, link),
    paths: {
      // Where the shell is by now, and where the task works that it stands beside.
      dirs: () => {
        const here = deck.session(session);
        const task = here?.beside ? deck.session(here.beside) : undefined;
        return [...new Set([here?.dir, task?.dir].filter((dir): dir is string => Boolean(dir)))];
      },
      find: async (dirs, paths) => {
        const box = deck.session(session)?.box;
        return box === undefined ? [] : deck.call(box, 'files.find', { box, dirs, paths });
      },
      open: (found, line) => {
        const here = deck.session(session);
        if (here === undefined || !props.shown) return;
        const { box, dir } = here;
        const at = { ...found, line };
        nav.open({ name: 'files', box, of: session, dir: dir || found.root, at }, { late: true });
      },
    },
  };
  // From here on it is ours, also what happens before it is seen.
  live?.give(owner);

  const begin = async (frame: HTMLElement): Promise<void> => {
    if (live === null) {
      const xterm = await load();
      if (gone) return;
      live = openLive({
        el,
        xterm,
        open: (size, sink) => deck.terminal(session, size, sink),
        owner,
      });
    }
    const { attached, paper } = live;
    let unfit = (): void => {};
    const sizes = new ResizeObserver(() => {
      unfit();
      unfit = later(() => paper.fit(font), SIZE_MS);
    });
    sizes.observe(el);
    undo.push(
      () => unfit(),
      () => sizes.disconnect(),
      onReturn(() => {
        if (props.shown) attached.claim();
      }),
      onHand(frame, () => attached.here()),
    );
    attached.way(online());
    give(props.early.take(session));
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
    if (!shown || begun || root === undefined) return;
    begun = true;
    begin(root).catch(failed);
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
      live?.attached.claim();
    },
  );
  createEffect(shown, (shown) => (shown ? deck.look(props.session) : undefined));
  // On a phone the keyboard would come up over what one wants to read.
  createEffect(taking, (paper) => {
    if (!hand) paper?.focus();
  });
  const isAway = createMemo(() => state().at === 'lost' || state().at === 'ended');
  createEffect(isAway, (away) => {
    el.className = [styles.screen, away && styles.away].filter(Boolean).join(' ');
  });
  createEffect(online, (way) => live?.attached.way(way));
  // A task that waits for its turn or has ended has none. With the next start there is a new one.
  const hasNone = createMemo(() =>
    isShell ? false : ['queued', 'ended'].includes(deck.session(session)?.state ?? 'ended'),
  );
  createEffect(hasNone, (none, before) => {
    if (before === true && !none && state().at === 'ended') live?.attached.again();
  });
  onCleanup(() => {
    gone = true;
    unsay();
    for (const each of undo) each();
    if (live === null) return;
    // A relay takes an open terminal for somebody who looks, and sends no message then that lol has
    // a question: lol's own goes with its page.
    if (isShell) pool.put(session, live);
    else live.dispose();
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
    const relay = deck.relayOf(session);
    const box = deck.session(session)?.box;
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
    if (live === null && root !== undefined) {
      setState({ at: 'opening' });
      begin(root).catch(failed);
    } else live?.attached.again();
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
      {el}
      <Show when={props.shown && props.focused && screen() === null && state().at === 'opening'}>
        <EarlyKeys early={props.early} place={session} onKeys={props.onKeys} />
      </Show>
      <div role="status">
        <Switch>
          <Match when={note() !== null}>
            <span class={styles.note}>
              <Show when={note() === 'copied'}>
                <Icon glyph={iconCheck} />
              </Show>
              {note() === 'copied' ? t('deck.copied') : t('term.clipboardRefused')}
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
            {isGone() ? t('deck.newTerminal') : t('term.again')} <Keys of="startAgain" />
          </Button>
        </div>
      </Show>
    </div>
  );
}
