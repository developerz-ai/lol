// What the framework's worker does its own way and this app needs another: a tap on a message goes
// on in the window that is open, and the app's icon says that something came while nobody looked.

/** From the worker to a page of the deck. */
export interface Told {
  /** Somebody tapped a message: the place it leads to, empty for wherever one is. */
  readonly go?: string;
  /** The icon says that something came. How much waits only a page knows. */
  readonly count?: true;
}

interface Page {
  readonly url: string;
  readonly visibilityState: 'visible' | 'hidden';
  focus(): Promise<unknown>;
  postMessage(told: Told): void;
}

interface Event {
  waitUntil(work: Promise<unknown>): void;
}

interface Tap extends Event {
  readonly notification: { readonly data?: { readonly url?: unknown } | null; close(): void };
  stopImmediatePropagation(): void;
}

export interface WorkerScope {
  addEventListener(type: 'notificationclick', hear: (event: Tap) => void): void;
  addEventListener(type: 'push', hear: (event: Event) => void): void;
  readonly location: { readonly origin: string };
  readonly navigator: { setAppBadge?(count?: number): Promise<void> };
  readonly clients: {
    matchAll(which: { type: 'window'; includeUncontrolled: true }): Promise<readonly Page[]>;
    openWindow(url: string): Promise<unknown>;
  };
}

/** It runs as text in the worker: nothing from outside of it is there but what it is given. */
export const answerPeople = (scope: WorkerScope, deck: string): void => {
  const { origin } = scope.location;
  /** The one that was looked at last is the first. */
  const pages = async (): Promise<readonly Page[]> => {
    const all = await scope.clients.matchAll({ type: 'window', includeUncontrolled: true });
    return all.filter(({ url }) => new URL(url).pathname === deck);
  };
  /** Where a message leads is in the message: to a place in the deck, and nowhere else. */
  const placeIn = (url: unknown): string => {
    try {
      const to = new URL(String(url), origin);
      return to.origin === origin && to.pathname === deck ? to.hash : '';
    } catch {
      return '';
    }
  };
  // Before the one of the framework, which opens a second window beside a deck that is elsewhere.
  scope.addEventListener('notificationclick', (event) => {
    event.stopImmediatePropagation();
    event.notification.close();
    const go = placeIn(event.notification.data?.url);
    const lead = async (): Promise<void> => {
      const [page] = await pages();
      if (page === undefined) {
        await scope.clients.openWindow(deck + go);
        return;
      }
      page.postMessage({ go });
      await page.focus();
    };
    event.waitUntil(lead());
  });
  // A page in sight counts by itself. One that sleeps hears it when it wakes, and puts its number
  // in the place of the dot.
  scope.addEventListener('push', (event) => {
    const mark = async (): Promise<void> => {
      const open = await pages();
      if (open.some(({ visibilityState }) => visibilityState === 'visible')) return;
      // Refused where the app is not installed.
      await scope.navigator.setAppBadge?.().catch(() => undefined);
      for (const page of open) page.postMessage({ count: true });
    };
    event.waitUntil(mark());
  });
};

/** In front of the worker the framework writes. */
export const withPeople = (worker: string, deck: string): string =>
  `(${answerPeople.toString()})(self,${JSON.stringify(deck)});\n${worker}`;
