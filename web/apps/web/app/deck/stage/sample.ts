// A fleet with one of everything: work, a question, a result nobody saw, a run only a person can
// move, a queue, a full disk, a server that does not answer.
import { longRun } from '../session/sample';
import { box, type Scene, session, vitals } from './scene';
import * as story from './story';

export const NOW = 1_766_660_000_000;

const MIN = 60_000;
const dir = (name: string, now: number, minutes: number, branch: string | null = 'main') => ({
  path: `/home/me/workspace/${name}`,
  name,
  branch,
  usedAt: now - minutes * MIN,
});

const key = {
  publicKey:
    'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIExampleExampleExampleExampleExampleExampleEx lol',
  fingerprint: 'SHA256:ExampleExampleExampleExampleExampleExample',
  source: 'made',
} as const;

export const sample = (now: number = NOW): Scene => {
  const prs = story.measured.prs;
  return {
    now,
    me: { uid: 'gh:1', login: 'octo', name: 'Octo Cat', avatar: null },
    relays: [
      {
        id: 'home',
        name: 'Home',
        address: 'relay.example.com',
        state: 'online',
        key,
        providers: [
          {
            name: 'openrouter',
            url: 'https://openrouter.ai/api/v1',
            key: '4f2a',
            sort: 'balanced',
            models: 291,
            addedAt: now - 9 * 24 * 60 * MIN,
          },
        ],
        defaults: { model: 'openrouter/z-ai/glm-5.4' },
      },
    ],
    boxes: [
      box('home', 'box-1', now, 0),
      box('home', 'box-2', now, 1, { vitals: vitals(now, 83, 74, 91) }),
      box('home', 'box-3-with-a-name-that-is-much-too-long', now, 2, {
        vitals: vitals(now, 3, 12, 34),
      }),
      box('home', 'box-4', now, 3, {
        state: 'offline',
        why: {
          code: 'offline',
          message: 'box-4 does not answer since 09:12.',
          fix: 'Is it switched on? The relay tries again every minute.',
        },
      }),
    ],
    sessions: [
      session('home', '1', 'box-1', now, {
        state: 'working',
        goal: story.GOAL,
        percent: 57,
        eta: { seconds: 21 * 60, range: 400 },
        todo: { done: 4, total: 7 },
        prs: prs.slice(0, 2),
        tokens: 840_000,
        costUsd: 3.1,
        costEstimated: true,
      }),
      session('home', '2', 'box-2', now, {
        name: 'acme/docs',
        dir: '/home/me/workspace/acme/docs',
        state: 'asking',
        goal: '/goal The docs get a site of their own, built and deployed by CI',
        startedAt: now - 3 * MIN,
        tokens: 48_000,
        costUsd: 0.12,
        ask: { questions: story.QUESTIONS, until: now + 42_000 },
      }),
      session('home', '3', 'box-1', now, {
        name: 'acme/api',
        dir: '/home/me/workspace/acme/api',
        state: 'done',
        goal: story.GOAL,
        percent: 100,
        startedAt: now - 42 * MIN,
        todo: { done: 7, total: 7 },
        prs,
        tokens: 1_240_000,
        costUsd: 6.1,
        unseen: true,
      }),
      session('home', '4', 'box-2', now, {
        name: 'acme/billing-and-subscriptions-service',
        dir: '/home/me/workspace/acme/billing-and-subscriptions-service',
        state: 'blocked',
        reason: 'openrouter: 402, no credit left',
        goal: '/goal invoices as PDF',
        percent: 30,
        startedAt: now - 90 * MIN,
        todo: { done: 1, total: 4 },
        tokens: 310_000,
        costUsd: 1.4,
      }),
      session('home', '5', 'box-2', now, {
        name: 'acme/mobile',
        dir: '/home/me/workspace/acme/mobile',
        state: 'queued',
        goal: '/goal the app starts in under a second',
        startedAt: now - 2 * MIN,
      }),
      session('home', '6', 'box-1', now, {
        kind: 'shell',
        beside: 'home/1',
        state: 'idle',
        model: null,
        runs: null,
      }),
      session('home', '9', 'box-2', now, {
        name: '~',
        dir: '/home/me',
        kind: 'shell',
        state: 'idle',
        model: null,
        runs: 'htop',
      }),
      session('home', '7', 'box-3-with-a-name-that-is-much-too-long', now, {
        name: 'acme/infra',
        dir: '/home/me/workspace/acme/infra',
        state: 'ended',
        reason: 'the server ran out of memory',
        goal: '/goal move the images to a registry',
        percent: 60,
        tokens: 90_000,
        costUsd: 0.4,
      }),
      session('home', '8', 'box-3-with-a-name-that-is-much-too-long', now, {
        name: 'acme/web',
        dir: '/home/me/workspace/acme/web',
        state: 'working',
        goal: '/goal the cart, the orders and the invoices work, with tests, in small PRs',
        percent: 12,
        eta: { seconds: 3 * 24 * 3600, range: null },
        startedAt: now - 3 * 24 * 60 * MIN,
        tokens: 210_000_000,
        costUsd: 212.4,
      }),
    ],
    events: {
      'home/1': story.working(now),
      'home/2': story.asking(now, now + 42_000),
      'home/3': story.done(now),
      'home/4': story.blocked(now),
      'home/7': story.working(now - 60 * MIN).slice(0, 40),
      'home/8': longRun(6000).map((event) => ({
        ...event,
        at: event.at - 1_766_656_000_000 + now,
      })),
    },
    todo: { 'home/8': story.LONG_LIST },
    dirs: {
      'home/box-1': [
        dir('acme/shop', now, 1, 'fix/voucher'),
        dir('acme/api', now, 40),
        dir('acme/infra', now, 60 * 26),
        dir('octo/dotfiles', now, 60 * 24 * 12),
      ],
      'home/box-2': [dir('acme/docs', now, 3), dir('acme/mobile', now, 60 * 5, null)],
      'home/box-3-with-a-name-that-is-much-too-long': [
        dir('acme/web', now, 12, 'feat/a-branch-with-a-name-that-is-long-too'),
        dir('acme/infra', now, 90),
      ],
    },
    models: [
      { ref: 'openrouter/z-ai/glm-5.4', name: 'GLM 5.4' },
      { ref: 'openrouter/anthropic/claude-opus-5.5', name: 'Claude Opus 5.5' },
      { ref: 'openrouter/openai/gpt-6.3-astra', name: 'GPT 6.3 Astra' },
    ],
  };
};

/** Nothing there yet: a relay, and no server. */
export const bare = (now: number = NOW): Scene => ({
  ...sample(now),
  boxes: [],
  sessions: [],
  events: {},
  dirs: {},
});

/** Just signed in: no relay either. */
export const empty = (now: number = NOW): Scene => {
  const [first] = sample(now).relays;
  return { ...bare(now), relays: [], ...(first === undefined ? {} : { joins: first }) };
};
