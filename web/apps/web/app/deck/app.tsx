// The deck: sidebar or bottom bar, the page of the place one is at, and what lies over it.
// Pages that carry weight of their own (a task with its terminal, the settings) load when opened.

import type { JSX } from '@solidjs/web';
import { visibleInterval } from '@ultimat3/core/page';
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import {
  createEffect,
  createMemo,
  createSignal,
  Errored,
  Loading,
  Match,
  onCleanup,
  onSettled,
  Show,
  Switch,
  untrack,
} from 'solid-js';
import styles from './app.module.scss';
import { AboutContext } from './aside/about-context';
import { type SignedOut, SignedOutSheet } from './files/signed-out';
import { Fleet } from './fleet/fleet';
import { HubAway, isCutOff } from './fleet/hub-away';
import { Apart, useBreakage } from './nav/apart';
import { BottomBar } from './nav/bottom-bar';
import { CloseQuestion } from './nav/close-question';
import { CloserContext, createCloser } from './nav/closer';
import { useFollow } from './nav/follow';
import { LinkSheet } from './nav/link-sheet';
import { type Nav, NavContext, useNav } from './nav/nav';
import { COMING, createOpener, OpenerContext } from './nav/new-terminal';
import { nothingOpen, staysNewest } from './nav/newest';
import { createPageTop, type PageTop } from './nav/page-top';
import type { SettingsSection } from './nav/place';
import { PlainNav } from './nav/plain-nav';
import { RelayLines } from './nav/relay-lines';
import { Shortcuts } from './nav/shortcuts';
import { createSide, SideContext } from './nav/side';
import { SideSheet } from './nav/side-sheet';
import { Sidebar } from './nav/sidebar';
import { TabTitle } from './nav/tab-title';
import { Button } from './parts/button';
import { Empty } from './parts/empty';
import { keepTyping } from './parts/keep-focus';
import { Kit } from './parts/kit';
import { ahead, part, setOver } from './parts/later';
import { createRenew, RenewContext, useRenew } from './parts/renew';
import { needsYou } from './parts/state';
import { Text, useT } from './parts/text';
import { ToastRegion, useToast } from './parts/toast';
import { DeckContext, useDeck } from './store/context';
import { quiet } from './store/relay';
import type { Deck, DeckId } from './store/types';
import { later } from './term/browser-host';
import { EarlyKeys } from './term/early-keys';
import { keepInSight, onKeyboard, type Seen, tellStyles } from './term/keyboard';
import { createPool, PoolContext } from './term/pool';
import { DesksContext, hearsOfDesks } from './term/splits';

const SessionPage = part(() => import('./session/session-page'), 'SessionPage');
const ShellsPage = part(() => import('./term/shells-page'), 'ShellsPage');
const About = part(() => import('./aside/about'), 'About');
const StartSheet = part(() => import('./start/start-sheet'), 'StartSheet');
const loadSetup = () => import('./setup/setup');
const Settings = part(loadSetup, 'Settings');
const FirstSteps = part(loadSetup, 'FirstSteps');
const Join = part(loadSetup, 'Join');
const AddBox = part(loadSetup, 'AddBox');
const KeysLeft = part(loadSetup, 'KeysLeft');
const Switcher = part(() => import('./nav/switcher'), 'Switcher');
const FilesWindow = part(() => import('./files/files-window'), 'FilesWindow');
const KeySheet = part(() => import('./nav/key-sheet'), 'KeySheet');
const BoxPage = part(() => import('./box/box-page'), 'BoxPage');

setOver(() => import('./parts/over'));

export interface DeckAppProps {
  readonly deck: Deck;
  readonly nav: Nav;
  readonly strings: CatalogSubset;
  readonly out: SignedOut;
}

export function DeckApp(props: DeckAppProps): JSX.Element {
  return (
    <Text strings={props.strings}>
      <Kit>
        <DeckContext value={props.deck}>
          <NavContext value={props.nav}>
            <RenewContext value={renewOfPage()}>
              <SideContext value={createSide(() => localStorage)}>
                <AboutContext value={About}>
                  <ToastRegion>
                    <Terminals>
                      <Frame />
                    </Terminals>
                    <SignedOutSheet out={props.out} />
                  </ToastRegion>
                </AboutContext>
              </SideContext>
            </RenewContext>
          </NavContext>
        </DeckContext>
      </Kit>
    </Text>
  );
}

const renewOfPage = (): (() => boolean) =>
  createRenew({
    page: document,
    online: () => navigator.onLine,
    // A sheet that is asked for and has not come is not open yet, and is there on the next page.
    isFree: () => nothingOpen(undefined, document),
    kept: () => sessionStorage,
    reload: () => location.reload(),
  });

/**
 * One place that opens and closes terminals, for every button and key that asks for it, and keeps
 * what is not in view.
 */
function Terminals(props: { readonly children: JSX.Element }): JSX.Element {
  const deck = useDeck();
  const toast = useToast();
  const opener = createOpener(deck, useNav(), toast);
  const pool = createPool(later);
  onCleanup(() => pool.clear());
  return (
    <OpenerContext value={opener}>
      <CloserContext value={createCloser(deck, toast)}>
        <PoolContext value={pool}>
          <DesksContext value={hearsOfDesks(() => localStorage)}>
            {props.children}
            <CloseQuestion />
          </DesksContext>
        </PoolContext>
      </CloserContext>
      <Show when={opener.opening() !== undefined}>
        <EarlyKeys early={opener.early} place={COMING} />
      </Show>
    </OpenerContext>
  );
}

function Frame(): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const onSession = (): boolean => nav.place().at === 'session';
  const follow = useFollow();
  const [seen, setSeen] = createSignal<Seen | null>(null);
  onSettled(() => {
    const root = document.documentElement;
    return onKeyboard(
      visualViewport,
      window,
      () => root.clientHeight,
      (seen) => {
        tellStyles(root.style, seen);
        setSeen(seen);
      },
    );
  });
  // Once for each height: who looks elsewhere on the page meanwhile is not called back.
  const height = createMemo(() => seen()?.height);
  createEffect(height, (height) => {
    if (height !== undefined) keepInSight(document.activeElement);
  });
  let main: HTMLElement | undefined;
  let top: PageTop | undefined;
  onCleanup(() => top?.stop());
  // What lol wrote has its own way to where one reads (`transcript-view.tsx`).
  const visit = createMemo(() => (onSession() ? undefined : nav.visit()));
  createEffect(visit, (visit) => {
    if (main === undefined) return;
    top ??= createPageTop(main, later);
    top.show(visit);
  });
  return (
    <div
      class={[styles.frame, seen() ? styles.typing : !onSession() && styles.barred] as string[]}
      // What is pressed are the links and buttons in it.
      ref={(el) => {
        el.addEventListener('click', follow);
        keepTyping(el);
      }}
    >
      <Apart instead={<PlainNav />}>
        <Sidebar />
      </Apart>
      <main
        ref={(el) => {
          main = el;
        }}
        class={styles.main}
        id="main"
      >
        {/* Over a keyboard is room for what one writes, and little more. */}
        <Show when={seen() === null}>
          <Apart>
            <RelayLines />
          </Apart>
        </Show>
        <Pages />
      </main>
      {/* A task's page has its own line to write in down there, and who types goes nowhere else. */}
      <Show when={!onSession() && seen() === null}>
        <Apart instead={<PlainNav bar />}>
          <BottomBar />
        </Apart>
      </Show>
      <div class={styles.covered} data-edge-bar />
      <Errored fallback={(error, reset) => <Unopened error={error()} again={reset} />}>
        <Sheets />
      </Errored>
      <Apart>
        <Show when={deck.keysLeft().length > 0}>
          <Loading>
            <KeysLeft />
          </Loading>
        </Show>
      </Apart>
      <Apart>
        <Shortcuts />
      </Apart>
      <Apart>
        <TabTitle />
      </Apart>
      <Apart>
        <SeenWhenLookedAt />
        <StaysNewest />
      </Apart>
      <Ahead />
    </div>
  );
}

function Ahead(): null {
  ahead(Switcher, StartSheet, SessionPage, ShellsPage, About, AddBox, BoxPage);
  return null;
}

function Pages(): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  /** The server whose terminals are in view; one that ended a moment ago is still one of them. */
  const shellsOf = createMemo(
    (before: { readonly shell: DeckId; readonly box: DeckId } | undefined) => {
      const place = nav.place();
      if (place.at !== 'session') return undefined;
      const { session: shell } = place;
      const session = deck.session(shell);
      if (session === undefined) return before?.shell === shell ? before : undefined;
      const isOwn = session.kind === 'shell' && session.beside === null;
      return isOwn ? { shell, box: session.box } : undefined;
    },
    { equals: (a, b) => a?.shell === b?.shell && a?.box === b?.box },
  );
  const shellsBox = createMemo(() => shellsOf()?.box);
  /** A task, also where the link names a shell beside it. */
  const taskId = createMemo((): DeckId | undefined => {
    const place = nav.place();
    if (place.at !== 'session' || shellsOf() !== undefined) return undefined;
    return deck.session(place.session)?.beside ?? place.session;
  });
  const boxId = createMemo((): DeckId | undefined => {
    const place = nav.place();
    return place.at === 'box' ? place.box : undefined;
  });
  const section = (): SettingsSection | undefined => {
    const place = nav.place();
    return place.at === 'settings' ? place.section : undefined;
  };
  const joining = createMemo(() => {
    const place = nav.place();
    return place.at === 'join' ? place : undefined;
  });
  /** Nothing to show yet, and nothing on its way. */
  const isNew = (): boolean => deck.ready() && deck.boxIds().length === 0 && settled(deck);
  return (
    <Errored
      fallback={(error, reset) => {
        return <Broken error={error()} again={reset} />;
      }}
    >
      <Loading fallback={<div class={styles.wait} />}>
        <Switch fallback={<Fleet />}>
          <Match when={shellsBox()} keyed>
            {(box) => <ShellsPage box={box} shell={shellsOf()?.shell ?? ''} />}
          </Match>
          <Match when={taskId()} keyed>
            {(id) => {
              const tab = (): string => {
                const place = nav.place();
                if (place.at !== 'session') return 'agent';
                return place.session === id ? (place.tab ?? 'agent') : place.session;
              };
              return <SessionPage id={id} tab={tab()} />;
            }}
          </Match>
          <Match when={boxId()} keyed>
            {(id) => <BoxPage id={id} />}
          </Match>
          <Match when={nav.place().at === 'settings'}>
            <Settings section={section()} />
          </Match>
          <Match when={joining()}>
            {(link) => <Join address={link().address} password={link().password} />}
          </Match>
          <Match when={(nav.place().at === 'setup' || isNew()) && isCutOff(deck)}>
            <HubAway />
          </Match>
          <Match when={nav.place().at === 'setup' || isNew()}>
            <FirstSteps />
          </Match>
        </Switch>
      </Loading>
    </Errored>
  );
}

/** Every relay has said what it has, or cannot. */
const settled = (deck: Deck): boolean =>
  deck.relays().every((relay) => relay.state() !== 'connecting');

function Broken(props: { readonly error: unknown; readonly again: () => void }): JSX.Element {
  const t = useT();
  const unloaded = useBreakage()(untrack(() => props.error));
  const renew = useRenew();
  onSettled(() => {
    if (unloaded) renew();
  });
  return (
    <div class={styles.broken}>
      <Empty
        title={unloaded ? t('deck.unloaded.title') : t('deck.broken.title')}
        action={
          <>
            <Button kind="primary" onClick={() => location.reload()}>
              {t('deck.reload')}
            </Button>
            <Button onClick={() => props.again()}>{t('deck.retry')}</Button>
          </>
        }
      >
        {unloaded ? t('deck.unloaded.words') : t('deck.broken.words')}
      </Empty>
    </div>
  );
}

/**
 * A sheet that could not be drawn is closed again, so that it can be asked for once more. Or the
 * page loads itself anew, and opens it.
 */
function Unopened(props: { readonly error: unknown; readonly again: () => void }): null {
  const nav = useNav();
  const toast = useToast();
  const renew = useRenew();
  const error = untrack(() => props.error);
  const unloaded = useBreakage()(error);
  onSettled(() => {
    if (unloaded && renew()) return;
    toast.fail(error);
    nav.close();
    props.again();
  });
  return null;
}

function Sheets(): JSX.Element {
  const deck = useDeck();
  const nav = useNav();
  const isAtTerminal = (): boolean => {
    const place = nav.place();
    if (place.at !== 'session') return false;
    return (place.tab ?? 'agent') !== 'agent' || deck.session(place.session)?.kind === 'shell';
  };
  return (
    <Loading>
      <Show when={nav.sheet()} keyed>
        {(sheet) => {
          // A dialog says that it was shut a turn later: another one may be open by then.
          const close = (): void => {
            if (nav.sheet() === sheet) nav.close();
          };
          switch (sheet.name) {
            case 'start':
              return (
                <StartSheet box={sheet.box} dir={sheet.dir} text={sheet.text} onClose={close} />
              );
            case 'add-box':
              return <AddBox relay={sheet.relay} onClose={close} />;
            case 'switch':
              return <Switcher pick={sheet.pick} onClose={close} />;
            case 'side':
              return <SideSheet onClose={close} />;
            case 'files':
              return <FilesWindow sheet={sheet} onClose={close} />;
            case 'keys':
              return <KeySheet at={untrack(isAtTerminal) ? 'panes' : undefined} onClose={close} />;
            case 'link':
              return <LinkSheet href={sheet.href} onClose={close} />;
            // The page under it draws it: it has what is in there.
            case 'about':
              return null;
          }
        }}
      </Show>
    </Loading>
  );
}

/** A finished run is looked at when its page is open in a tab somebody sees. */
function SeenWhenLookedAt(): null {
  const deck = useDeck();
  const nav = useNav();
  const unseen = createMemo((): DeckId | undefined => {
    const place = nav.place();
    if (place.at !== 'session') return undefined;
    // Ticks: a tab that was behind another comes to the front.
    deck.now();
    const session = deck.session(place.session);
    if (session === undefined || !needsYou(session) || !session.unseen) return undefined;
    return document.visibilityState === 'visible' ? session.id : undefined;
  });
  createEffect(unseen, (session) => {
    if (session !== undefined) void deck.call(session, 'session.seen', { session }).catch(quiet);
  });
  return null;
}

function StaysNewest(): null {
  const nav = useNav();
  const t = useT();
  const toast = useToast();
  onSettled(() =>
    'serviceWorker' in navigator
      ? staysNewest({
          worker: navigator.serviceWorker,
          page: document,
          isFree: () => nothingOpen(nav.sheet(), document),
          reload: () => location.reload(),
          // Without a network there is nothing new to be had: it is asked again.
          ask: () =>
            void navigator.serviceWorker
              .getRegistration()
              .then((kept) => kept?.update())
              .catch(quiet),
          tell: () =>
            toast.keep(t('deck.newer'), {
              label: t('deck.reload'),
              run: () => location.reload(),
            }),
          now: () => performance.now(),
          later: (run, ms) => {
            const id = setTimeout(run, ms);
            return () => clearTimeout(id);
          },
          every: visibleInterval,
        })
      : undefined,
  );
  return null;
}
