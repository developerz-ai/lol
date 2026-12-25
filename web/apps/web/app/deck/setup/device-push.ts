// Whether this browser on this device is told when a task needs its person.
import {
  browserPushHost,
  iosInstallGuidance,
  type PushClientHost,
  type PushRegistrationLike,
  type PushSubscriptionInput,
  pushPermission,
  subscribeToPush,
  unsubscribeFromPush,
} from '@ultimat3/pwa/client';
import { browserClient } from '../../../shared/browser-client';

export type PushState =
  | 'on'
  | 'off'
  /** Somebody said no to the browser's question; only the browser's settings undo that. */
  | 'denied'
  /** An iPhone tells only pages that are on its home screen. */
  | 'home-screen'
  | 'none';

export interface PushPage {
  readonly host: PushClientHost;
  readonly userAgent: string;
  /** Opened from the home screen, as an app. */
  readonly standalone: boolean;
  readonly registration: () => Promise<PushRegistrationLike | undefined>;
  readonly save: (subscription: PushSubscriptionInput) => Promise<unknown>;
  readonly remove: (subscription: { readonly endpoint: string }) => Promise<unknown>;
}

export interface DevicePush {
  /** What this device can do, and does. Asks nobody anything. */
  state(): Promise<PushState>;
  /** From a click: a browser asks its question only then. */
  on(): Promise<PushState | 'failed'>;
  off(): Promise<PushState | 'failed'>;
}

export const devicePush = (page: PushPage): DevicePush => {
  const { host } = page;
  /** The browser's own push service, or the way to it: nothing a person can read is in it. */
  const orFailed = async (work: () => Promise<PushState | 'failed'>) => {
    try {
      return await work();
    } catch {
      return 'failed';
    }
  };
  return {
    async state() {
      const permission = pushPermission(host);
      if (permission === 'unsupported') {
        const guide = iosInstallGuidance(page.userAgent, page.standalone);
        return guide === null ? 'none' : 'home-screen';
      }
      if (permission === 'denied') return 'denied';
      if (permission === 'prompt') return 'off';
      const held = await (await page.registration())?.pushManager.getSubscription();
      return held === null || held === undefined ? 'off' : 'on';
    },
    on: () =>
      orFailed(async () => {
        // Without its worker the browser would be waited for without an end.
        if ((await page.registration()) === undefined) return 'failed';
        const { status } = await subscribeToPush({ save: page.save }, host);
        if (status === 'subscribed') return 'on';
        return status === 'denied' ? 'denied' : 'none';
      }),
    off: () =>
      orFailed(async () => {
        await unsubscribeFromPush({ remove: page.remove }, host);
        return 'off';
      }),
  };
};

export const pushPage = (): PushPage => ({
  host: browserPushHost(),
  userAgent: navigator.userAgent,
  standalone: matchMedia('(display-mode: standalone)').matches,
  registration: async () => navigator.serviceWorker.getRegistration(),
  save: (subscription) => browserClient.pushOn(subscription),
  remove: (subscription) => browserClient.pushOff(subscription),
});
