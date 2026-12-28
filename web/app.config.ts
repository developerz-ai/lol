// The one config file. Everything the app needs to boot is here, typed and validated at startup —
// a missing value fails the boot with the exact command that fixes it, never at the first request.
// A named export, never a default: the CLI and the runtime both import `config` by name.
import type { EnvSchema } from '@ultimat3/core';
import { defineConfig, defineEnv, defineMeasurementActor, userActor } from '@ultimat3/core';

/** Every key a deployed web process must have; a laptop and a test run need none of them. */
const DEPLOYED = {
  required: false,
  requiredIn: ['staging', 'production'],
  role: 'web',
} as const;

export const envSchema = {
  DATABASE_URL: {
    type: 'url',
    required: false,
    requiredIn: ['staging', 'production'],
    description: 'Postgres 18. Empty under x dev: a database embedded in the process.',
  },
  PORT: {
    type: 'port',
    default: 4300,
    description: 'The port the web role listens on.',
  },
  APP_URL: {
    ...DEPLOYED,
    type: 'url',
    description:
      'Where this hub lives, https://lol.developerz.ai. The issuer of its tokens and the address GitHub returns to.',
  },
  SESSION_SECRET: {
    ...DEPLOYED,
    type: 'string',
    secret: true,
    description: 'Seals the sign-in cookie. Generate: openssl rand -hex 32',
  },
  GITHUB_CLIENT_ID: {
    ...DEPLOYED,
    type: 'string',
    description:
      'Of the GitHub App. Its callback URL is <APP_URL>/auth/sso/github/callback; it needs no permission. Empty under x dev: a made-up GitHub signs you in.',
  },
  GITHUB_CLIENT_SECRET: {
    ...DEPLOYED,
    type: 'string',
    secret: true,
    description: 'Of the same GitHub App.',
  },
  HCAPTCHA_SITE_KEY: {
    type: 'string',
    required: false,
    role: 'web',
    description:
      'Of hCaptcha, with HCAPTCHA_SECRET: whoever signs in shows first that they are a person. Empty, both of them: nobody is asked.',
  },
  HCAPTCHA_SECRET: {
    type: 'string',
    required: false,
    role: 'web',
    secret: true,
    description: 'Of the same hCaptcha account. One of the two without the other does not start.',
  },
  HUB_SIGNING_KEY: {
    ...DEPLOYED,
    type: 'string',
    secret: true,
    description:
      'Signs the tokens relays accept. Generate: openssl genpkey -algorithm ed25519 -outform DER | base64 -w0',
  },
  HUB_SIGNING_KEY_OTHER: {
    type: 'string',
    required: false,
    secret: true,
    description:
      'Published beside the first, never signs. To change keys: put the new one here, deploy, swap the two, deploy.',
  },
} satisfies EnvSchema;

/** Checked once, before anything listens: every key that is missing is named at once. */
export const env = defineEnv(envSchema);

export const config = defineConfig({
  name: 'lol',
  site: { favicon: 'assets/favicon.svg' },
  cache: { tiers: ['request-memo', 'lru'] },
  jobs: { queues: ['default'], concurrency: 1 },
  // The deck talks to relays, never to a live query here.
  realtime: { enabled: false },
  // Read by both replicas, so a page of one build finds its files at the other.
  assets: { retain: { disk: 'postgres', builds: 3 } },
  pwa: {
    enabled: true,
    push: true,
    // Who a push service writes to when something is wrong with this sender.
    vapid: { subject: 'https://lol.developerz.ai' },
    offline: { fallback: '/offline', neverCache: ['/auth/', '/api/', '/.well-known/'] },
    name: 'lol',
    description: 'Every server, and what lol does on it.',
    colors: {
      light: { themeColor: '#ffffff', backgroundColor: '#ffffff' },
      dark: { themeColor: '#131317', backgroundColor: '#131317' },
    },
  },
  theme: { defaultMode: 'system' },
  // Where a browser with no session is sent by a page that asks for one.
  auth: { signInPath: '/sign-in' },
  ai: { mcp: { expose: false } },
});

/** Who the build measures the signed-in pages as: anybody with an account. */
defineMeasurementActor(async () => {
  const { MEMBER } = await import('./apps/web/shared/roles');
  return userActor({ id: 'x-build-measure', roles: [MEMBER] });
});
