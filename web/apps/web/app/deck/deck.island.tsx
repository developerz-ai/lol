// The deck in the browser: one small app in one island. Everything personal is read here, from
// the browser's own copy first, so that the page itself is the same for everybody.
import { render } from '@solidjs/web';
import { mountOver } from '@ultimat3/render/client';
import { deckStrings } from '@web/i18n/deck';
import { flush } from 'solid-js';
import { keepPlace, takePlace } from '../../shared/place-keeper';
import { hearLaunches, hearWorker, type Launches, takeOffer } from '../pwa/in-page';
import { DeckApp } from './app';
import { createSignedOut } from './files/signed-out';
import { createNav } from './nav/nav';
import { startKit } from './parts/kit';
import { translatorOf } from './parts/translator';
import { hearInstall } from './setup/install';
import { browserHost } from './store/browser';
import { isOthers } from './store/cache';
import { createDeck } from './store/deck';
import { browserHub } from './store/hub';
import { storeWords } from './store/words';

/**
 * To the edges of the glass. The framework writes this tag and has no setting for it; without
 * `cover` every `safe-area-inset` is 0, and a phone paints bars of its own around the deck.
 */
const coverScreen = (): void => {
  const viewport = document.querySelector('meta[name="viewport"]');
  const content = viewport?.getAttribute('content') ?? '';
  if (content !== '' && !content.includes('viewport-fit')) {
    viewport?.setAttribute('content', `${content}, viewport-fit=cover`);
  }
};

/** None: the page is one file for everybody, and what it says is part of the script. */
export type DeckProps = Record<never, never>;

export function mount(el: HTMLElement, _props: DeckProps): () => void {
  startKit();
  // Signing in went over GitHub and lost the place: it was kept here.
  // It can hold the password of a relay, so it is not for somebody else who signed in here.
  const place = takePlace();
  const host = browserHost();
  if (place !== null && !isOthers(host)) history.replaceState(null, '', place);
  const out = createSignedOut(() => {
    keepPlace();
    // In place of this entry: a join link and its password do not stay behind the back button.
    location.replace('/sign-in');
  });
  const deck = createDeck({
    hub: browserHub(),
    host,
    words: storeWords(translatorOf(deckStrings)),
    signedOut: out.tell,
  });
  const nav = createNav(window);
  takeOffer(nav, location.hash);
  hearLaunches((window as { readonly launchQueue?: Launches }).launchQueue, nav);
  const deafen = [
    hearInstall(),
    hearWorker(navigator.serviceWorker, nav, () => {
      void navigator.setAppBadge?.(deck.needs().length).catch(() => undefined);
    }),
  ];
  // What was kept is there for the first drawing, not for the second.
  flush();
  coverScreen();
  const undraw = mountOver(el, (root) =>
    render(() => <DeckApp deck={deck} nav={nav} strings={deckStrings} out={out} />, root),
  );
  return () => {
    undraw();
    for (const each of deafen) each();
    nav.stop();
    deck.stop();
  };
}
