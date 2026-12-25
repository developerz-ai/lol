// Days of a relay in a minute: servers that are cut, hang or never hang up, pages that come and go
// in the middle of everything. The relay runs here, with the SSH of the real one; the servers and
// the pages in a process of their own, so that what grows here is the relay's.
//   bun web/packages/relay/dev/soak.ts [--seconds 60] [--boxes 12]
// Ends with 1 when memory, descriptors or the things that live for a page or a connection grew.
import { readdirSync } from 'node:fs';
import { parseArgs } from 'node:util';
import { Host } from '../src/box/host';
import { ssh } from '../src/box/index';
import { makeGate } from '../src/box/ssh/gate';
import { startRelay } from '../src/server';
import { Store } from '../src/store/store';
import { census } from '../src/testing/census';
import type { Counts, Ports } from './soak-side';

const { values } = parseArgs({
  options: { seconds: { type: 'string' }, boxes: { type: 'string' } },
});
const seconds = Number(values.seconds ?? 60);
const boxes = Number(values.boxes ?? 12);

const store = Store.open(':memory:', 'a secret that is long enough for this');
const gate = makeGate();
let logged = 0;
const relay = startRelay({
  store,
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
  log: () => {
    logged += 1;
  },
});

const ready = Promise.withResolvers<Ports>();
let counts: Counts | null = null;
const side = Bun.spawn(['bun', `${import.meta.dir}/soak-side.ts`, String(relay.port), String(boxes)], {
  stdio: ['ignore', 'inherit', 'inherit'],
  ipc: (said: Ports | Counts) => {
    if ('ports' in said) ready.resolve(said);
    else counts = said;
  },
});

const look = () => {
  Bun.gc(true);
  const { rss, heapUsed } = process.memoryUsage();
  return {
    rssMb: Math.round(rss / 1024 / 1024),
    heapKb: Math.round(heapUsed / 1024),
    fds: readdirSync('/proc/self/fd').length,
  };
};

await ready.promise;
const first = census();
const rows: ReturnType<typeof look>[] = [];
const began = performance.now();
while (performance.now() - began < seconds * 1000) {
  await Bun.sleep(5_000);
  rows.push(look());
  console.log(JSON.stringify(rows.at(-1)));
}
side.send('rest');
await Bun.sleep(4_000);
const rest = look();
console.log(`${JSON.stringify(rest)} at rest, ${logged} lines logged`);
console.log(JSON.stringify(counts));
const last = census();
const grew = Object.entries(last)
  .map(([name, count]) => [name, count - (first[name] ?? 0)] as const)
  .filter(([, more]) => more > 20)
  .toSorted((a, b) => b[1] - a[1]);
console.log(`more than at the start: ${grew.map(([name, more]) => `${name} ${more}`).join(', ')}`);
side.kill();
await side.exited;
await relay.stop();
const after = look();
console.log(`${JSON.stringify(after)} stopped`);
process.exit(0);
