// The worlds of the fake relay. Every name in them is made up.
import { type BoxPlot, NO_KEY } from './box';

export type ScenarioName = 'empty' | 'busy' | 'trouble';

export interface ScenarioBox {
  readonly name: string;
  readonly host: string;
  readonly user: string;
  readonly plot: BoxPlot;
}

export interface Scenario {
  readonly boxes: readonly ScenarioBox[];
  readonly providers: readonly {
    readonly name: string;
    readonly url: string;
    readonly key: string | null;
  }[];
}

const providers: Scenario['providers'] = [
  { name: 'openrouter', url: 'https://openrouter.ai/api/v1', key: 'sk-or-scripted-0a1b' },
  { name: 'work.router', url: 'https://router.example.com', key: 'mar_live_scripted_2c3d' },
];

const box = (name: string, last: number, plot: BoxPlot, user = 'root'): ScenarioBox => ({
  name,
  host: `203.0.113.${last}`,
  user,
  plot,
});

const busy: Scenario = {
  providers,
  boxes: [
    box('shop', 11, {
      country: 'DE',
      cores: 8,
      ram: 16,
      cpu: 64,
      mem: 58,
      disk: 61,
      sessions: [
        {
          name: 'acme/shop',
          goal: 'let a customer change an order after paying, until it is packed',
          until: 0.55,
          rounds: 6,
          forever: true,
        },
        {
          name: 'acme/shop-admin',
          goal: 'show refunds in the order list and let support filter by them',
          until: 'asking',
          unseen: true,
        },
        {
          name: 'acme/docs',
          goal: 'write the page about changing an order',
          until: 0.02,
          queued: true,
        },
      ],
    }),
    box('api', 12, {
      country: 'FI',
      cores: 4,
      cpu: 48,
      sessions: [
        {
          name: 'acme/api',
          goal: 'move the rate limits into the gateway',
          until: 0.4,
          rounds: 2,
          noEta: true,
          forever: true,
        },
        { name: 'acme/api', goal: '', until: 0.02, shell: true },
        { name: 'acme/gateway', goal: '', until: 0.02, shell: true },
      ],
    }),
    box('mobile', 13, {
      country: 'US',
      cpu: 6,
      sessions: [
        {
          name: 'acme/mobile',
          goal: 'fix the crash when the basket is empty',
          until: 'done',
          unseen: true,
        },
        {
          name: 'acme/mobile-web',
          goal: 'make the app work without a connection, and send what was done when it is back',
          until: 0.3,
          rounds: 3,
          grows: true,
          forever: true,
        },
      ],
    }),
    box('docs', 14, {
      country: 'NL',
      cpu: 3,
      disk: 84,
      sessions: [
        {
          name: 'acme/docs',
          goal: 'check every link and fix the broken ones',
          until: 'done',
        },
      ],
    }),
    box('data', 15, {
      country: 'JP',
      cores: 16,
      ram: 64,
      cpu: 71,
      mem: 77,
      sessions: [
        {
          name: 'acme/reports',
          goal: 'make the monthly report run in under a minute',
          until: 0.9,
          rounds: 40,
          forever: true,
        },
        {
          name: 'acme/warehouse',
          goal: 'split the import into parts that can be run again',
          until: 0.55,
          rest: 'parked',
          reason: 'the accounts of work.router are used up until 14:05',
        },
      ],
    }),
    box('playground', 16, {
      country: null,
      cpu: 2,
      sessions: [
        {
          name: 'acme/labs',
          goal: 'try the new search and say if it is worth it',
          until: 0.55,
          rest: 'paused',
        },
        { name: 'acme/labs', goal: '', until: 0.02, shell: true, external: true },
      ],
    }),
    box('ci', 17, {
      country: 'BR',
      cpu: 35,
      sessions: [
        {
          name: 'acme/pipelines',
          goal: 'cut the build to five minutes',
          until: 0.55,
          rest: 'stopped',
          reason: 'stopped by /stop',
          report: 'The cache is in, the split of the tests is not. The branch is pushed.',
        },
      ],
    }),
    box('staging', 18, { country: 'SG', cpu: 1, mem: 22 }, 'deploy'),
    box('backup', 19, { country: 'FR', cores: 2, ram: 4, cpu: 1, disk: 72, gh: null, dirs: [] }),
  ],
};

const trouble: Scenario = {
  providers,
  boxes: [
    box('shop', 31, {
      cpu: 88,
      mem: 91,
      disk: 91,
      sessions: [
        {
          name: 'acme/shop',
          goal: 'pay with a card that is saved',
          until: 0.55,
          rest: 'blocked',
          reason: 'openrouter: the balance is empty',
          report:
            'The form and the server side are done. I cannot go on: openrouter says that the balance is empty. Top it up, or pick another model with `/model`, and write "go on".',
          unseen: true,
        },
        {
          name: 'acme/api',
          goal: 'find the slow query on the order page',
          until: 0.55,
          ended: true,
          unseen: true,
        },
      ],
    }),
    box('api', 32, {
      state: 'offline',
      why: {
        code: 'offline',
        message: 'The server does not answer since 09:12.',
        fix: 'Is it on? The relay tries again by itself.',
      },
      sessions: [
        {
          name: 'acme/api',
          goal: 'move the rate limits into the gateway',
          until: 0.55,
          rest: 'paused',
        },
      ],
    }),
    box('docs', 33, {
      state: 'refused',
      why: NO_KEY,
    }),
    box('mail', 35, {
      state: 'refused',
      reinstalled: true,
      why: {
        code: 'host_key_changed',
        message: 'This server shows another key than before.',
        fix: 'If you reinstalled it, say so. If not, do not connect: ask your provider.',
        seen: 'SHA256:5vYkQ0m3w1uJ2n8Zr4XcTgLhB7dEoPsAiKfRjNqVxMe',
      },
    }),
    box('worker', 34, {
      sudo: false,
      gh: null,
      failed: {
        step: 'system',
        detail: 'ripgrep and gh are missing, and this user has no sudo. lol works without them.',
      },
    }),
  ],
};

export const SCENARIOS: Readonly<Record<ScenarioName, Scenario>> = {
  empty: { providers: [], boxes: [] },
  busy,
  trouble,
};
