// What this app hands the framework's boot, under `x dev` and in the container alike: the routes no
// action or page can be, and what stands in front of all of them. Every port (rate limits, push
// subscriptions, one-time sign-in claims) stays the framework's own, over Postgres, so two replicas
// agree.
import type { RuntimeOverrides } from '@ultimat3/cli/serve';
import { postgresDisk } from './app/assets/disk';
import { appAuth } from './app/auth/auth';
import { signInPolicy } from './app/auth/sign-in-policy';
import { authRoutes } from './app/auth/wiring';
import { jwksRoute } from './app/keys/routes';
import { notifyRoute } from './app/push/notify';
import { deviceStore } from './app/push/repo';
import { frontDoor } from './app/pwa/front-door';
import { joinRoute, relayScriptRoute } from './app/relays/routes';
import { captchaKeys } from './shared/captcha';

export const runtime = {
  storage: postgresDisk(),
  pushSubscriptionStore: deviceStore(),
  middleware: [
    ...(captchaKeys() === undefined ? [] : [signInPolicy]),
    frontDoor(() => appAuth().sessions.policy.cookieName),
  ],
  routes: [...authRoutes, jwksRoute, notifyRoute, relayScriptRoute, joinRoute],
} satisfies RuntimeOverrides;
