// Days of a relay in a minute: servers that are cut, stand still or never hang up, pages that come
// and go in the middle of everything. The relay is the real one with its SSH, and what is left of it
// at rest is counted: a page, a view or a connection that stays is a relay that grows for months.
//   bun web/packages/relay/dev/soak.ts [--seconds 60] [--boxes 12]     ends with 1 when it grew
import { existsSync, readdirSync } from 'node:fs';
import { parseArgs } from 'node:util';
import { Host } from '../src/box/host';
import { ssh } from '../src/box/index';
import { makeGate } from '../src/box/ssh/gate';
import { refuse } from '../src/problem';
import { type Relay, startRelay } from '../src/server';
import { Store } from '../src/store/store';
import { census } from '../src/testing/census';
import { type Side, startSide } from './soak-side';

const openRelay = (): Relay => {
  // Its ten minutes are a second here.
  const gate = makeGate(() => performance.now() * 600);
  return startRelay({
    store: Store.open(':memory:', 'a secret that is long enough for this'),
    ssh: {
      ...ssh,
      host: (env, events) => new Host(env, events, { pauses: [0.05], againMs: 20, gate }),
    },
    verifier: {
      verify: async (token) => ({
        me: { uid: token, login: token, name: token, avatar: null },
        until: Date.now() + 3_600_000,
      }),
    },
    notifier: { send: async () => 'sent' },
    dial: async () => '127.0.0.1',
    password: 'lol',
    info: { id: 'soak', name: 'soak', version: 'soak' },
    hub: null,
    hostname: '127.0.0.1',
    port: 0,
    proxies: 0,
  });
};

/** The servers and the pages in a process of their own, so that what grows here is the relay's. */
const startApart = async (relay: number, boxes: number, workWithin: number): Promise<Side> => {
  const ready = Promise.withResolvers<void>();
  const args = [relay, boxes, workWithin].map(String);
  const child = Bun.spawn(['bun', `${import.meta.dir}/soak-side.ts`, ...args], {
    stdio: ['ignore', 'inherit', 'inherit'],
    ipc: () => ready.resolve(),
    onExit: () =>
      ready.reject(refuse('no_work', 'the other side ended before anybody was at work')),
  });
  await ready.promise;
  return {
    rest: () => child.send('rest'),
    stop: async () => {
      child.kill();
      await child.exited;
    },
  };
};

export interface Left {
  readonly what: string;
  readonly count: number;
  readonly most: number;
}

export interface SoakOptions {
  readonly seconds: number;
  readonly boxes: number;
  /** A process for the other side; without it the numbers are of both. */
  readonly apart: boolean;
  readonly log: (line: string) => void;
  /** Milliseconds for the first terminal to be open. */
  readonly workWithin?: number;
}

/**
 * A page stays for as long as something it asked for is under way. One that asked a server that went
 * silent waits until SSH gives that connection up: 40 s, and up to 20 s to make it before.
 * Twice that, for a machine that is busy.
 */
const REST_WITHIN = 120_000;
/** A server that is busy signs nobody in for a while. */
const WORK_WITHIN = 60_000;
/** To count is to stop everything for a while, those timers too: not more often than this. */
const COUNT_EVERY = 3_000;

/** Only Linux has them in /proc; all else a soak looks at is the same on macOS. */
export const descriptors = (dir = '/proc/self/fd'): string =>
  existsSync(dir) ? `${readdirSync(dir).length}` : 'not counted (no /proc here)';

/** What is left once the pages are gone. */
export const soak = async (options: SoakOptions): Promise<readonly Left[]> => {
  const { seconds, boxes, apart, log, workWithin = WORK_WITHIN } = options;
  const relay = openRelay();
  let side: Side | undefined;
  const tell = (when: string): void => {
    Bun.gc(true);
    const { rss, heapUsed } = process.memoryUsage();
    const [mb, kb] = [Math.round(rss / 1024 / 1024), Math.round(heapUsed / 1024)];
    log(`${when.padStart(8)}  rss ${mb} MB  heap ${kb} KB  descriptors ${descriptors()}`);
  };
  try {
    side = await (apart ? startApart : startSide)(relay.port, boxes, workWithin);
    for (let at = 0; at < seconds; at += 5) {
      await Bun.sleep(Math.min(5, seconds - at) * 1000);
      tell(`${Math.min(at + 5, seconds)} s`);
    }
    side.rest();
    // What was on its way ends by itself, the last of it when a server that stands still is given up.
    const until = performance.now() + REST_WITHIN;
    for (;;) {
      const now = census();
      const left = [
        { what: 'Page', count: now.Page ?? 0, most: 0 },
        { what: 'Connection', count: now.Connection ?? 0, most: 0 },
        { what: 'Following', count: now.Following ?? 0, most: 0 },
        // The line to each server, and one more where it had no room.
        ...(apart ? [{ what: 'Client', count: now.Client ?? 0, most: 2 * boxes }] : []),
      ];
      if (left.every(({ count, most }) => count <= most) || performance.now() > until) {
        tell('at rest');
        return left;
      }
      await Bun.sleep(COUNT_EVERY);
    }
  } finally {
    await relay.stop();
    await side?.stop();
  }
};

if (import.meta.main) {
  const { values } = parseArgs({
    options: { seconds: { type: 'string' }, boxes: { type: 'string' } },
  });
  const [seconds, boxes] = [Number(values.seconds ?? 60), Number(values.boxes ?? 12)];
  const left = await soak({ seconds, boxes, apart: true, log: console.log });
  for (const { what, count, most } of left) {
    console.log(`${count > most ? 'GREW' : 'ok  '}  ${what} ${count}, at most ${most}`);
  }
  process.exit(left.some(({ count, most }) => count > most) ? 1 : 0);
}
