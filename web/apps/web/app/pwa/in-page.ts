// What reaches a page of the deck from outside of it: a message that was tapped, and the app that is
// opened once more by its icon, by what the icon offers, or by a link.
import type { Nav } from '../deck/nav/nav';
import { placeOf, type Sheet } from '../deck/nav/place';
import type { Told } from './worker';

type Goes = Pick<Nav, 'go' | 'open'>;

/** What the icon offers (`app.config.ts`): each lies over the page, so it is no place in it. */
const OFFERS: Readonly<Record<string, Sheet>> = {
  '#/new/task': { name: 'start' },
  '#/new/terminal': { name: 'switch', pick: 'terminal' },
};

const goTo = (nav: Goes, hash: string): void => {
  const sheet = OFFERS[hash];
  if (sheet === undefined) nav.go(placeOf(hash));
  else nav.open(sheet);
};

/** The page was opened by what the icon offers. From here on its address is the page below. */
export const takeOffer = (nav: Goes, hash: string): void => {
  const sheet = OFFERS[hash];
  if (sheet === undefined) return;
  nav.go({ at: 'fleet' }, { replace: true });
  nav.open(sheet);
};

/** As Chromium has it. */
export interface Launches {
  setConsumer(consumer: (launch: { readonly targetURL?: string }) => void): void;
}

/** The app is open and was opened again: it stays the one window, and goes where that leads. */
export const hearLaunches = (launches: Launches | undefined, nav: Goes): void => {
  let isLater = false;
  launches?.setConsumer(({ targetURL }) => {
    const hash = targetURL === undefined ? '' : new URL(targetURL).hash;
    // The icon alone has no place: whoever presses it wants to be where they were.
    if (isLater && hash !== '') goTo(nav, hash);
  });
  // What had come by then is handed over at once: that is how this page was opened, and after a
  // reload it is told once more.
  isLater = true;
};

type Hears = Pick<ServiceWorkerContainer, 'addEventListener' | 'removeEventListener'>;

export const hearWorker = (
  worker: Hears | undefined,
  nav: Goes,
  /** Puts the number of what waits on the icon. */
  count: () => void,
): (() => void) => {
  // Others speak here as well: a player, and the framework of a new release.
  const hear = ({ data, ports }: MessageEvent<Told | null>): void => {
    if (data?.count === true) count();
    if (!data?.go) return;
    goTo(nav, data.go);
    // Else the worker takes it that nobody hears it, and leads the page by its address.
    ports[0]?.postMessage(true);
  };
  worker?.addEventListener('message', hear);
  return () => worker?.removeEventListener('message', hear);
};
