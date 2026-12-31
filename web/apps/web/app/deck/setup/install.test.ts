// lol as an app: what the browser offers is heard before anybody looks for it.
import { afterEach, beforeEach, expect, test } from 'bun:test';
import { hearInstall, installer, isApp } from './install';

const NAMES = ['window', 'matchMedia', 'navigator'] as const;
const own = NAMES.map((name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const);
let page: EventTarget;
let isOpenedAsApp: boolean;
let userAgent: string;

beforeEach(() => {
  page = new EventTarget();
  isOpenedAsApp = false;
  userAgent = 'Mozilla/5.0 (X11; Linux x86_64)';
  const fakes: Record<(typeof NAMES)[number], unknown> = {
    window: page,
    matchMedia: (query: string) => ({
      matches: query === '(display-mode: standalone)' && isOpenedAsApp,
    }),
    navigator: {
      get userAgent() {
        return userAgent;
      },
    },
  };
  for (const name of NAMES) {
    Object.defineProperty(globalThis, name, { value: fakes[name], configurable: true });
  }
});
afterEach(() => {
  for (const [name, was] of own) {
    if (was === undefined) Reflect.deleteProperty(globalThis, name);
    else Object.defineProperty(globalThis, name, was);
  }
});

const offer = (outcome: 'accepted' | 'dismissed') => {
  let asked = 0;
  const event = Object.assign(new Event('beforeinstallprompt', { cancelable: true }), {
    prompt: async () => {
      asked += 1;
    },
    userChoice: Promise.resolve({ outcome }),
  });
  page.dispatchEvent(event);
  return { event, asked: () => asked };
};

test('the offer is kept, asked with once at a press, and is gone with the answer', async () => {
  const stop = hearInstall();
  expect(installer()?.canInstall()).toBe(false);
  const { event, asked } = offer('accepted');
  // The browser's own bar over the page would be a second place for it.
  expect(event.defaultPrevented).toBe(true);
  expect([installer()?.canInstall(), asked()]).toEqual([true, 0]);
  expect(await installer()?.prompt()).toBe('accepted');
  expect([installer()?.canInstall(), asked()]).toEqual([false, 1]);
  stop();
  expect(installer()).toBeUndefined();
  expect(offer('accepted').event.defaultPrevented).toBe(false);
});

test('an iPhone is told the way, and in the app itself there is none', () => {
  userAgent = 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X)';
  const stop = hearInstall();
  expect(installer()?.iosGuidance).not.toBeNull();
  stop();
  isOpenedAsApp = true;
  expect(isApp()).toBe(true);
  hearInstall();
  expect(installer()?.iosGuidance).toBeNull();
});
