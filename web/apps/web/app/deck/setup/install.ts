// lol as an app of its own, with a window and an icon. A browser says once that it could, soon after
// the page has loaded: so it is heard from the start, and the offer stands in the settings.
import { type InstallController, installController } from '@ultimat3/pwa/client';

let here: InstallController | undefined;

/** Opened from its icon and not in a tab. */
export const isApp = (): boolean => matchMedia('(display-mode: standalone)').matches;

/** First thing on the page. Answers how to stop. */
export const hearInstall = (): (() => void) => {
  const heard = installController({
    host: {
      addEventListener: (type, hear) => window.addEventListener(type, hear),
      removeEventListener: (type, hear) => window.removeEventListener(type, hear),
      userAgent: navigator.userAgent,
      standalone: isApp(),
      now: () => performance.now(),
    },
    // Nobody is asked by the page: they look for it in the settings.
    minEngagementMs: 0,
  });
  here = heard;
  return () => {
    heard.dispose();
    if (here === heard) here = undefined;
  };
};

/** What this browser can do about it; `undefined` where nobody listens. */
export const installer = (): InstallController | undefined => here;
