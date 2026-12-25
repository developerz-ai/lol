// Days of a relay in a minute: servers that are cut, stand still or never hang up, pages that come
// and go in the middle of everything. The relay is the real one with its SSH, and what is left of it
// at rest is counted: a page, a view or a connection that stays is a relay that grows for months.
//   bun web/packages/relay/dev/soak.ts [--seconds 60] [--boxes 12]     ends with 1 when it grew
import { readdirSync } from 'node:fs';
import { parseArgs } from 'node:util';
import { Host } from '../src/box/host';
import { ssh } from '../src/box/index';
import { makeGate } from '../src/box/ssh/gate';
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
const startApart = async (relay: number, boxes: number): Promise<Pick<Side, 'rest' | 'stop'>> => {
  const ready = Promise.withResolvers<void>();
  const child = Bun.spawn(['bun', `${import.meta.dir}/soak-side.ts`, `${relay}`, `${boxes}`], {
    stdio: ['ignore', 'inherit', 'inherit'],
    ipc: () => ready.resolve(),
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
}

/** A last request can wait for a server that stands still, for half a minute. */
const PAGES = 9;

/** What is left once the pages are gone. */
export const soak = async (options: SoakOptions): Promise<readonly Left[]> => {
  const { seconds, boxes, apart, log } = options;
  const relay = openRelay();
  const side = await (apart ? startApart : startSide)(relay.port, boxes);
  const tell = (when: string): void => {
    Bun.gc(true);
    const { rss, heapUsed } = process.memoryUsage();
    const [mb, kb] = [Math.round(rss / 1024 / 1024), Math.round(heapUsed / 1024)];
    const fds = readdirSync('/proc/self/fd').length;
    log(`${when.padStart(8)}  rss ${mb} MB  heap ${kb} KB  descriptors ${fds}`);
  };
  try {
    for (let at = 0; at < seconds; at += 5) {
      await Bun.sleep(Math.min(5, seconds - at) * 1000);
      tell(`${Math.min(at + 5, seconds)} s`);
    }
    side.rest();
    await Bun.sleep(2_000); // sockets are let go a second after their goodbye
    tell('at rest');
    const left = census();
    return [
      { what: 'Page', count: left.Page ?? 0, most: 0 },
      { what: 'Connection', count: left.Connection ?? 0, most: PAGES },
      { what: 'Following', count: left.Following ?? 0, most: 0 },
      ...(apart ? [{ what: 'Client', count: left.Client ?? 0, most: 2 * boxes }] : []),
    ];
  } finally {
    await relay.stop();
    await side.stop();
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
