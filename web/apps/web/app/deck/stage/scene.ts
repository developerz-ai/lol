// What a fake deck is made of: plain data, all of it made up.
import type {
  Box,
  Defaults,
  Dir,
  KeptKeys,
  LinkEvent,
  Me,
  Problem,
  Provider,
  Session,
  SshKey,
  TodoItem,
  Vitals,
} from '@web/protocol';
import type { DeckId, HubRelay, RelayState } from '../store/types';

export interface SceneRelay extends HubRelay {
  readonly state: RelayState;
  /** When it last spoke; by default, now. */
  readonly seenAt?: number | null | undefined;
  readonly key: SshKey;
  readonly providers: readonly Provider[];
  readonly defaults: Defaults;
  readonly why?: Problem;
  readonly providerFailed?: { readonly url: string; readonly why: Problem };
  /** Unset: a relay from before it kept an old key. */
  readonly oldKeyDays?: number;
  /** What it cannot clean up when one leaves it. */
  readonly keeps?: readonly KeptKeys[];
}

/** What a test changes; `undefined` takes away what may be missing. */
export type Change<T> = { readonly [K in keyof T]?: T[K] | undefined };

/** Ids of boxes and sessions are `DeckId`s, as the deck gives them. */
export interface Scene {
  readonly now: number;
  readonly me: Me;
  readonly relays: readonly SceneRelay[];
  /** What a relay that is joined later looks like; unset: as the first one. */
  readonly joins?: SceneRelay;
  readonly boxes: readonly Box[];
  readonly sessions: readonly Session[];
  /** What each session said so far; older ones come as pages of `session.earlier`. */
  readonly events: Readonly<Record<DeckId, readonly LinkEvent[]>>;
  /** The todo list as it stood before the events shown first. */
  readonly todo: Readonly<Record<DeckId, readonly TodoItem[]>>;
  readonly dirs: Readonly<Record<DeckId, readonly Dir[]>>;
  readonly models: readonly { readonly ref: string; readonly name: string }[];
}

export const GB = 1024 ** 3;
const MB = 1024 ** 2;

export const vitals = (
  at: number,
  cpu: number,
  mem: number,
  disk: number,
  total: { readonly ram: number; readonly disk: number } = { ram: 16, disk: 320 },
): Vitals => ({
  at,
  cpu,
  load: [cpu / 12, cpu / 15, cpu / 20],
  mem: { used: (mem / 100) * total.ram * GB, total: total.ram * GB },
  swap: { used: 0, total: 4 * GB },
  disk: { used: (disk / 100) * total.disk * GB, total: total.disk * GB },
  net: { rx: 1.2 * MB, tx: 0.3 * MB },
  top: [
    { pid: 4242, name: 'bun test', cpu: cpu / 2, mem: 1.4 * GB },
    { pid: 881, name: 'postgres', cpu: 3, mem: 0.5 * GB },
    { pid: 4100, name: 'lol', cpu: 1, mem: 60 * MB },
  ],
});

export const box = (
  relay: string,
  id: string,
  now: number,
  order: number,
  rest: Partial<Box> = {},
): Box => ({
  id: `${relay}/${id}`,
  name: id,
  host: `203.0.113.${10 + order}`,
  port: 22,
  user: 'root',
  state: 'online',
  order,
  limit: 2,
  facts: {
    hostname: id,
    os: 'Ubuntu 26.04',
    arch: 'x86_64',
    cores: 8,
    cpu: { model: 'AMD EPYC Processor (with IBPB)', cores: 4, threads: 8, mhz: 2795 },
    ram: 16 * GB,
    disk: 320 * GB,
    bootedAt: now - 40 * 24 * 3600 * 1000,
    sudo: true,
    docker: true,
    lol: '1.9.0',
    gh: 'octo',
  },
  vitals: vitals(now, 24, 41, 52),
  setup: (['connect', 'system', 'memory', 'lol', 'providers', 'github', 'workspace'] as const).map(
    (step) => ({ id: step, state: 'done' }),
  ),
  care: { alerts: [] },
  ...rest,
});

export const session = (
  relay: string,
  id: string,
  at: string,
  now: number,
  rest: Partial<Session> = {},
): Session => ({
  id: `${relay}/${id}`,
  box: `${relay}/${at}`,
  kind: 'lol',
  beside: null,
  external: false,
  dir: '/home/me/workspace/acme/shop',
  name: 'acme/shop',
  state: 'idle',
  goal: null,
  percent: null,
  eta: null,
  startedAt: now - 28 * 60_000,
  changedAt: now - 30_000,
  todo: { done: 0, total: 0 },
  prs: [],
  tokens: 0,
  costUsd: null,
  costEstimated: false,
  model: 'router/glm-5.4',
  ask: null,
  unseen: false,
  ...rest,
});
