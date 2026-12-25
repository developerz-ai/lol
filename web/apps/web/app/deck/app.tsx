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
  onSettled,
  Show,
  Switch,
  untrack,
} from 'solid-js';
import styles from './app.module.scss';
import { BoxPage } from './box/box-page';
import { Fleet } from './fleet/fleet';
import { BottomBar } from './nav/bottom-bar';
import { type Nav, NavContext, useNav } from './nav/nav';
import type { SettingsSection } from './nav/place';
import { PlainNav } from './nav/plain-nav';
import { RelayLines } from './nav/relay-lines';
import { Shortcuts } from './nav/shortcuts';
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

const SessionPage = part(() => import('./session/session-page'), 'SessionPage');
const StartSheet = part(() => import('./start/start-sheet'), 'StartSheet');
const Settings = part(() => import('./setup/settings'), 'Settings');
const FirstSteps = part(() => import('./setup/first-steps'), 'FirstSteps');
const Join = part(() => import('./setup/join'), 'Join');
const AddBox = part(() => import('./setup/add-box'), 'AddBox');
const Switcher = part(() => import('./nav/switcher'), 'Switcher');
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
            <ToastRegion>
              <Frame />
            </ToastRegion>
          </NavContext>
        </DeckContext>
      </Kit>
    </Text>
  );
}

function Frame(): JSX.Element {
  const nav = useNav();
  const onSession = (): boolean => nav.place().at === 'session';
  return (
    <div class={styles.frame}>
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
        <Shortcuts />
      </Apart>
      <Apart>
        <TabTitle />
      </Apart>
      <Apart>
        <SeenWhenLookedAt />
      </Apart>
      <Ahead />
    </div>
  );
}

function Ahead(): null {
  ahead(Switcher, StartSheet, SessionPage);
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
  const sessionId = createMemo((): DeckId | undefined => {
    const place = nav.place();
    return place.at === 'session' ? place.session : undefined;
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
          <Match when={sessionId()} keyed>
            {(id) => {
              const tab = (): string | undefined => {
                const place = nav.place();
                return place.at === 'session' ? place.tab : undefined;
              };
              return <SessionPage id={id} tab={tab() ?? 'agent'} />;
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
  const close = (): void => nav.close();
  return (
    <Loading>
      <Show when={nav.sheet()} keyed>
        {(sheet) => {
          switch (sheet.name) {
            case 'start':
              return <StartSheet box={sheet.box} dir={sheet.dir} onClose={close} />;
            case 'add-box':
              return <AddBox relay={sheet.relay} onClose={close} />;
            case 'switch':
              return <Switcher onClose={close} />;
            case 'keys':
              return <KeySheet onClose={close} />;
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
