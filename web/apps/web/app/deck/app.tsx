// The deck: sidebar or bottom bar, the page of the place one is at, and what lies over it.
// Pages that carry weight of their own (a task with its terminal, the settings) load when opened.

import type { JSX } from '@solidjs/web';
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import {
  createEffect,
  createMemo,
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
import { BoxPage } from './box/box-page';
import { Fleet } from './fleet/fleet';
import { BottomBar } from './nav/bottom-bar';
import { CloseQuestion } from './nav/close-question';
import { CloserContext, createCloser } from './nav/closer';
import { useFollow } from './nav/follow';
import { LinkSheet } from './nav/link-sheet';
import { type Nav, NavContext, useNav } from './nav/nav';
import { COMING, createOpener, OpenerContext } from './nav/new-terminal';
import { nothingOpen, staysNewest } from './nav/newest';
import type { SettingsSection } from './nav/place';
import { PlainNav } from './nav/plain-nav';
import { RelayLines } from './nav/relay-lines';
import { Shortcuts } from './nav/shortcuts';
import { createSide, SideContext, useSide } from './nav/side';
import { SideSheet } from './nav/side-sheet';
import { Sidebar } from './nav/sidebar';
import { TabTitle } from './nav/tab-title';
import { Button } from './parts/button';
import { Empty } from './parts/empty';
import { Kit } from './parts/kit';
import { ahead, isUnloaded, part, setOver } from './parts/later';
import { needsYou } from './parts/state';
import { Text, useT } from './parts/text';
import { ToastRegion, useToast } from './parts/toast';
import { DeckContext, useDeck } from './store/context';
import { quiet } from './store/relay';
import type { Deck, DeckId } from './store/types';
import { later } from './term/browser-host';
import { EarlyKeys } from './term/early-keys';
import { createPool, PoolContext } from './term/pool';
import { DesksContext, hearsOfDesks } from './term/splits';

const SessionPage = part(() => import('./session/session-page'), 'SessionPage');
const ShellsPage = part(() => import('./term/shells-page'), 'ShellsPage');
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

setOver(() => import('./parts/over'));

export interface DeckAppProps {
  readonly deck: Deck;
  readonly nav: Nav;
  readonly strings: CatalogSubset;
}

export function DeckApp(props: DeckAppProps): JSX.Element {
  return (
    <Text strings={props.strings}>
      <Kit>
        <DeckContext value={props.deck}>
          <NavContext value={props.nav}>
            <SideContext value={createSide(() => localStorage)}>
              <ToastRegion>
                <Terminals>
                  <Frame />
                </Terminals>
              </ToastRegion>
            </SideContext>
          </NavContext>
        </DeckContext>
      </Kit>
    </Text>
  );
}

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
  const side = useSide();
  const onSession = (): boolean => nav.place().at === 'session';
  const follow = useFollow();
  return (
    <div
      class={[styles.frame, { [styles.narrow ?? '']: side.narrow() }] as string[]}
      // What is pressed are the links in it.
      ref={(el) => el.addEventListener('click', follow)}
    >
      <Apart instead={<PlainNav />}>
        <Sidebar />
      </Apart>
      <main class={styles.main} id="main">
        <Apart>
          <RelayLines />
        </Apart>
        <Pages />
      </main>
      {/* A task's page has its own line to write in down there. */}
      <Show when={!onSession()}>
        <Apart instead={<PlainNav bar />}>
          <BottomBar />
        </Apart>
      </Show>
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
  ahead(Switcher, StartSheet, SessionPage, ShellsPage, AddBox);
  return null;
}

/**
 * What to do about a part that broke; answers whether it only did not load. The page says that
 * something is wrong, the console what. What was kept of the relays goes, or the next visit breaks
 * as well; it stays when they have nothing to do with it.
 */
const useBreakage = (): ((error: unknown) => boolean) => {
  const deck = useDeck();
  return (error) => {
    reportError(error);
    if (isUnloaded(error)) return true;
    deck.distrust();
    return false;
  };
};

/**
 * A part that breaks takes no other with it: whatever a relay sent, one can still get to the
 * settings and take that relay off.
 */
function Apart(props: {
  readonly instead?: JSX.Element;
  readonly children: JSX.Element;
}): JSX.Element {
  const broke = useBreakage();
  return (
    <Errored
      fallback={(error) => {
        broke(error());
        return props.instead;
      }}
    >
      {props.children}
    </Errored>
  );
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

/** A sheet that could not be drawn is closed again, so that it can be asked for once more. */
function Unopened(props: { readonly error: unknown; readonly again: () => void }): null {
  const nav = useNav();
  const toast = useToast();
  const error = untrack(() => props.error);
  useBreakage()(error);
  onSettled(() => {
    toast.fail(error);
    nav.close();
    props.again();
  });
  return null;
}

function Sheets(): JSX.Element {
  const nav = useNav();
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
              return <KeySheet onClose={close} />;
            case 'link':
              return <LinkSheet href={sheet.href} onClose={close} />;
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
  onSettled(() =>
    'serviceWorker' in navigator
      ? staysNewest({
          worker: navigator.serviceWorker,
          page: document,
          isFree: () => nothingOpen(nav.sheet(), document),
          reload: () => location.reload(),
          later: (run, ms) => {
            const id = setTimeout(run, ms);
            return () => clearTimeout(id);
          },
        })
      : undefined,
  );
  return null;
}
