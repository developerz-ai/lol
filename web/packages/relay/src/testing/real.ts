// A member of a relay whose servers are real ones: its hosts, their SSH and what runs over it, with
// nothing in between but the test's own sshd.
import type { Box } from '@web/protocol';
import { ssh } from '../box';
import { Host } from '../box/host';
import type { BoxHost, KeyPair } from '../box/port';
import { type Gate, makeGate } from '../box/ssh/gate';
import { furnish } from '../box/testing/host';
import { type Sshd, type SshdOptions, startSshd } from '../box/testing/sshd';
import { Member } from '../member';
import { Store } from '../store/store';
import { Uploads } from '../uploads';

/** The keys that may sign in at a server. */
export const FILE = '.ssh/authorized_keys';
export const me = { uid: 'gh:1', login: 'ann', name: 'Ann', avatar: null };

/** A member of a relay with real connections, and servers that know the key they came with. */
export const startReal = async (first?: KeyPair, gate: () => Gate = makeGate) => {
  await using made = new AsyncDisposableStack();
  const store = Store.open(':memory:', 'a secret that is long enough for this');
  const key = first ?? (await ssh.makeKey());
  const clock = { now: 1_800_000_000_000 };
  store.join(me, key, 1);
  const logs: string[] = [];
  const hosts = new Map<string, BoxHost>();
  const waiting = new Set<() => void>();
  const look = (): void => {
    for (const each of waiting) each();
  };
  const run = (): Member =>
    new Member(me, store.of(me.uid), {
      ssh: {
        ...ssh,
        host: (env, events) => {
          const host = new Host(
            env,
            {
              ...events,
              box: (box) => {
                events.box(box);
                look();
              },
            },
            { gate: gate(), pauses: [0], installer: 'file:///none' },
          );
          hosts.set(env.spec.id, host);
          return host;
        },
      },
      dial: async () => '127.0.0.1',
      notifier: { send: async () => 'sent' },
      uploads: new Uploads(() => clock.now),
      log: (line, thrown) => logs.push(`${line} ${thrown ?? ''}`),
      providers: {
        fetch: async () => new Response(null, { status: 404 }),
        dial: async () => '127.0.0.1',
        now: () => clock.now,
        sleep: async () => {},
        version: 'test',
        device: 'test',
        log: () => {},
      },
    });
  let member = run();
  made.defer(() => member.close(1001, 'over'));
  const servers = made.use(new AsyncDisposableStack());
  const all = made.move();
  return {
    store: store.of(me.uid),
    key,
    clock,
    logs,
    member: () => member,
    /** A server with the member's key in its file, on the list and connected. */
    async server(options: SshdOptions = {}, host = 'one.example.com', at?: Sshd) {
      const sshd = at ?? servers.use(await startSshd({ readsKeys: true, ...options }));
      if (at === undefined) {
        await furnish(sshd);
        await sshd.write(FILE, `# mine\n${key.publicKey}\n`);
      }
      return { id: this.add({ host }, sshd), sshd };
    },
    /** A server on the list whose host key somebody has said yes to, before it is asked for it. */
    add(input: { readonly host: string; readonly password?: string }, sshd: Sshd): string {
      const { id } = member.addBox({ user: 'dev', port: sshd.port, ...input });
      store.of(me.uid).notes(id).set('hostkey', sshd.hostKey);
      return id;
    },
    box: (id: string): Box => member.host(id).box(),
    until: (done: () => boolean): Promise<void> =>
      new Promise((resolve) => {
        const check = (): void => {
          if (!done()) return;
          waiting.delete(check);
          resolve();
        };
        waiting.add(check);
        check();
      }),
    async restart() {
      await member.close(1001, 'restart');
      member = run();
    },
    [Symbol.asyncDispose]: () => all.disposeAsync(),
  };
};
export type Real = Awaited<ReturnType<typeof startReal>>;

export const online = (it: Real, id: string) => it.until(() => it.box(id).state === 'online');
export const away = async (it: Real, id: string, sshd: Sshd) => {
  await sshd.listen(false);
  await it.until(() => it.box(id).state === 'offline');
};
/** It has the key of now, and the relay keeps no other for it. */
export const settled = async (it: Real, id: string): Promise<void> => {
  while (it.store.oldKeys(id).length > 0) await Bun.sleep(5);
  await online(it, id);
};
