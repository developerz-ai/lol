// The relay's one port: the WebSocket, uploads, health, and a page that says what this is.
import type { KeptKeys, Millis, RelayInfo } from '@web/protocol';
import { UPLOAD_PART_BYTES } from '@web/protocol';
import type { Ssh } from './box/port';
import { Brake } from './brake';
import { CLOSE_LEFT, Connection, type ConnectionParts } from './connection';
import { openConsole } from './console';
import { Member, type MemberParts } from './member';
import type { Notifier } from './notify';
import { FULL, type Page } from './page';
import { problemIn, refuse } from './problem';
import type { Fetch } from './providers/models';
import { type Dial, networkOf } from './reach';
import { sleepUntil } from './sleep';
import type { Store } from './store/store';
import type { Identity, Verifier } from './token';
import { Uploads } from './uploads';

export interface RelayOptions {
  readonly store: Store;
  readonly ssh: Ssh;
  readonly verifier: Verifier;
  readonly notifier: Notifier;
  readonly dial: Dial;
  readonly password: string;
  readonly info: RelayInfo;
  /** The only origin whose pages may connect; `null` in dev: any. */
  readonly hub: string | null;
  readonly hostname: string;
  readonly port: number;
  /** How many proxies in front add to `X-Forwarded-For`. */
  readonly proxies: number;
  /** The socket file `relay setup` talks to; without it nobody is set up from the console. */
  readonly console?: string;
  /**
   * Whether the update that has started this relay may still be taken back, and its data with it.
   * Nobody gets in then: what they did would be gone, and who had left would be a member again.
   */
  readonly isOnTrial?: () => boolean;
  readonly fetch?: Fetch;
  readonly now?: () => Millis;
  readonly sleep?: (millis: number, signal: AbortSignal) => Promise<void>;
  readonly log?: (line: string, thrown?: unknown) => void;
}

export interface Relay {
  readonly port: number;
  /** What is over goes: late sockets, idle uploads, old keys. */
  sweep(): void;
  /** Looks whether an operator took a member out, with a command beside this process. */
  look(): void;
  stop(): Promise<void>;
}

const SWEEP = 15_000;
const LOOK = 1_000;
const FRAME_BYTES = 1024 * 1024;
/** Sockets of one address that said no `hello` yet: many tabs, or an office after a restart. */
const MOST_STRANGERS = 32;
/** How long an address at most waits that sent what no page does; its neighbours wait with it. */
const NOISE_PAUSE = 60_000;
/** Past this a page does not read at all: its socket is closed, and it comes back. */
const STUCK_BYTES = 16 * 1024 * 1024;

/** Where a file goes, by what the address of its parts says; each of them names the same. */
interface Goal {
  readonly session: string;
  readonly write: (body: ReadableStream<Uint8Array>) => Promise<{ readonly path: string }>;
}

const toSession = (member: Member, session: string, name: string, size: number): Goal => {
  if (name === '' || name.length > 255) throw refuse('invalid', 'The file needs a name.');
  const host = member.hostOf(session);
  return { session, write: (body) => host.upload(session, name, body, size) };
};
/** `seen`: the file there that it takes the place of. */
const toPath = (
  member: Member,
  box: string,
  path: string,
  size: number,
  seen: string | undefined,
): Goal => {
  const { files } = member.host(box);
  return {
    session: `${box} ${path}`,
    write: (body) => files.put(path, body, size, seen),
  };
};

const front = (name: string, hub: string | null): Response => {
  const link =
    hub === null ? '' : `<p><a href="${Bun.escapeHTML(hub)}">${Bun.escapeHTML(hub)}</a></p>`;
  const html = `<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width"><meta name="robots" content="noindex"><title>${Bun.escapeHTML(name)}</title><h1>${Bun.escapeHTML(name)}</h1><p>This is a lol relay. It connects the page below to its members' servers.</p>${link}</html>`;
  return new Response(html, {
    headers: {
      'content-type': 'text/html; charset=utf-8',
      'content-security-policy': "default-src 'none'; frame-ancestors 'none'",
      'referrer-policy': 'no-referrer',
      'x-content-type-options': 'nosniff',
    },
  });
};

export const startRelay = (options: RelayOptions): Relay => {
  const { store, hub } = options;
  const now = options.now ?? Date.now;
  const isOnTrial = options.isOnTrial ?? (() => false);
  const log = options.log ?? (() => {});
  const brake = new Brake(now);
  const noise = new Brake(now, NOISE_PAUSE);
  const uploads = new Uploads(now);
  const members = new Map<string, Member>();
  const connections = new Set<Connection>();
  const ended = new AbortController();
  let stopping = false;

  const memberParts: MemberParts = {
    ssh: options.ssh,
    dial: options.dial,
    notifier: options.notifier,
    uploads,
    log,
    providers: {
      fetch: options.fetch ?? fetch,
      dial: options.dial,
      now,
      sleep: options.sleep ?? sleepUntil,
      version: options.info.version,
      device: options.info.name,
      log,
    },
  };
  const load = (me: Identity['me']): Member => {
    const member = new Member(me, store.of(me.uid), memberParts);
    members.set(me.uid, member);
    return member;
  };
  for (const me of store.members()) load(me);
  /** Set up from the console and not here yet: no member until they gave the password. */
  const invited = new Set(store.invited());
  const memberOf = (uid: string) => (invited.has(uid) ? undefined : members.get(uid));

  /** Whose keys are still being taken off their servers. */
  const goodbyes = new Set<Promise<unknown>>();
  /** Not one who has left: who joined again since then is another one, in the same rows. */
  const isHere = (member: Member): boolean => members.get(member.me.uid) === member;
  /** For good: the rows are deleted already. */
  const end = async (member: Member, reason: string, asks?: Page): Promise<readonly KeptKeys[]> => {
    if (isHere(member)) {
      members.delete(member.me.uid);
      invited.delete(member.me.uid);
    }
    const goodbye = member.leave(CLOSE_LEFT, reason, asks);
    goodbyes.add(goodbye);
    try {
      return await goodbye;
    } finally {
      goodbyes.delete(goodbye);
    }
  };

  const parts: ConnectionParts = {
    ssh: options.ssh,
    verifier: options.verifier,
    brake,
    password: options.password,
    now,
    log,
    info: options.info,
    member: memberOf,
    async join({ me }) {
      const key = await options.ssh.makeKey();
      const already = members.get(me.uid); // from another page, while the key was made
      if (already !== undefined) {
        if (invited.delete(me.uid)) {
          store.arrived(me.uid, now());
          log(`${me.login} joined`);
        }
        return already;
      }
      if (stopping) throw refuse('offline', 'The relay is restarting.');
      store.join(me, key, now());
      log(`${me.login} joined`);
      return load(me);
    },
    rename(member, { me }) {
      const old = member.me;
      if (old.login === me.login && old.name === me.name && old.avatar === me.avatar) return;
      store.rename(me);
      member.me = me;
    },
    async leave(member, page) {
      if (isHere(member)) {
        if (stopping) throw refuse('offline', 'The relay is restarting.');
        store.leave(member.me.uid);
        log(`${member.me.login} left`);
      }
      return end(member, 'left', page);
    },
    noise(address) {
      noise.wrong([address]);
      const wait = noise.wait([address]);
      // For the operator: when this is the address of a proxy, everybody waits (RELAY_PROXIES).
      if (wait > 0) log(`${address} sends what no page does: shut out for ${wait / 1000} s`);
    },
  };

  const addressOf = (request: Request, peer: string | undefined): string => {
    const chain = (request.headers.get('x-forwarded-for') ?? '').split(',').map((a) => a.trim());
    // From the right: what stands further left is what the client itself claims.
    const said = options.proxies === 0 ? undefined : chain.at(-options.proxies);
    return networkOf(said || peer || 'unknown');
  };

  const mayOpen = (address: string): boolean => {
    if (noise.wait([address]) > 0) return false;
    let strangers = 0;
    for (const one of connections) if (one.stranger && one.address === address) strangers += 1;
    return strangers < MOST_STRANGERS;
  };

  const allows = (origin: string | null): boolean => hub === null || origin === hub;
  const isShut = (): boolean => stopping || isOnTrial();

  const upload = async (request: Request, url: URL): Promise<Response> => {
    const origin = request.headers.get('origin');
    const headers = { 'access-control-allow-origin': origin ?? 'null', vary: 'origin' };
    if (!allows(origin)) return new Response(null, { status: 403 });
    if (request.method === 'OPTIONS') {
      const preflight = {
        ...headers,
        'access-control-allow-methods': 'POST',
        'access-control-allow-headers': 'authorization, content-type',
        'access-control-max-age': '86400',
      };
      return new Response(null, { status: 204, headers: preflight });
    }
    if (request.method !== 'POST') return new Response(null, { status: 405, headers });
    // As for a socket. With no problem in it the page tries again, as when nobody answers.
    if (isShut()) return new Response(null, { status: 503, headers });
    try {
      const token = /^Bearer (\S+)$/.exec(request.headers.get('authorization') ?? '')?.[1];
      const { me } = await options.verifier.verify(token ?? '');
      const member = memberOf(me.uid);
      if (member === undefined) throw refuse('not_member', 'You have not joined this relay yet.');
      const read = (name: string) => url.searchParams.get(name) ?? '';
      const [size, at] = [Number(read('size') || Number.NaN), Number(read('at') || Number.NaN)];
      if (!Number.isSafeInteger(size) || !Number.isSafeInteger(at) || size < 0 || at < 0) {
        throw refuse('invalid', 'size and at are bytes.');
      }
      // Only who says so replaces something, and says which file that is.
      const seen = read('over') === '1' ? read('seen') : undefined;
      const { session, write } = url.searchParams.has('box')
        ? toPath(member, read('box'), read('path'), size, seen)
        : toSession(member, read('session'), read('name'), size);
      const bytes = await uploads.read(me.uid, request);
      const part = { member: me.uid, session, size, at, id: url.searchParams.get('id'), bytes };
      const taken = await uploads.take(part, write);
      return Response.json(taken, { headers });
    } catch (thrown) {
      const problem = problemIn(thrown);
      if (problem === null) log('an upload failed', thrown);
      const error = problem ?? { code: 'internal', message: 'The file could not be sent.' };
      const status =
        problem === null ? 500 : ({ bad_token: 401, not_member: 403 }[problem.code] ?? 400);
      return Response.json({ error }, { status, headers });
    }
  };

  const healthy = (): Response => {
    store.check();
    return new Response('ok\n');
  };

  const server = Bun.serve<{ readonly address: string; connection?: Connection }>({
    hostname: options.hostname,
    port: options.port,
    maxRequestBodySize: UPLOAD_PART_BYTES + 1024,
    async fetch(request, bun) {
      const url = new URL(request.url);
      switch (url.pathname) {
        case '/ws': {
          if (!allows(request.headers.get('origin'))) return new Response(null, { status: 403 });
          if (isShut()) return new Response(null, { status: 503 });
          const address = addressOf(request, bun.requestIP(request)?.address);
          if (!mayOpen(address)) return new Response(null, { status: 429 });
          if (bun.upgrade(request, { data: { address } })) return undefined;
          return new Response(null, { status: 426, headers: { upgrade: 'websocket' } });
        }
        case '/upload':
          return upload(request, url);
        case '/healthz':
          return healthy();
        case '/readyz':
          return stopping ? new Response('stopping\n', { status: 503 }) : healthy();
        case '/':
          return front(options.info.name, hub);
        default:
          return new Response(null, { status: 404 });
      }
    },
    error(thrown) {
      log('a request failed', thrown);
      return new Response(null, { status: 500 });
    },
    websocket: {
      // Each page has a memory of what it got: the numbers of a server are like the last ones, and go
      // in a fifth of the bytes. 0.1 MB a page.
      perMessageDeflate: { compress: 'dedicated', decompress: 'shared' },
      maxPayloadLength: FRAME_BYTES,
      backpressureLimit: STUCK_BYTES,
      closeOnBackpressureLimit: true,
      idleTimeout: 60,
      open(ws) {
        const wire = {
          send: (data: string | Uint8Array<ArrayBuffer>, compress: boolean) => {
            ws.send(data, compress);
          },
          buffered: () => ws.getBufferedAmount(),
          close: (code: number, reason: string) => {
            // A goodbye waits behind what nobody reads, and would keep all of it here.
            if (ws.getBufferedAmount() < FULL) ws.close(code, reason);
            else ws.terminate();
          },
        };
        ws.data.connection = new Connection(wire, ws.data.address, parts);
        connections.add(ws.data.connection);
      },
      message: (ws, data) => ws.data.connection?.message(data),
      drain: (ws) => ws.data.connection?.drained(),
      close(ws, code) {
        const { connection } = ws.data;
        if (connection === undefined) return;
        connections.delete(connection);
        connection.closed(code);
      },
    },
  });

  const setups =
    options.console === undefined
      ? null
      : openConsole(options.console, {
          ssh: options.ssh,
          isOnTrial,
          listed: () => store.listed(),
          member: (uid) => members.get(uid),
          async invite(uid) {
            const key = await options.ssh.makeKey();
            const already = members.get(uid);
            if (already !== undefined) return already;
            const me = { uid, login: uid, name: uid, avatar: null };
            store.invite(me, key);
            invited.add(uid);
            return load(me);
          },
          sleep: (millis) => (options.sleep ?? sleepUntil)(millis, ended.signal),
          log,
        });

  const sweep = (): void => {
    for (const connection of connections) connection.sweep();
    for (const member of members.values()) member.sweep();
    uploads.sweep();
    brake.sweep();
    noise.sweep();
  };
  const look = (): void => {
    if (!store.changedElsewhere()) return;
    for (const [uid, member] of members) {
      if (store.has(uid)) continue;
      log(`${member.me.login} was removed`);
      void end(member, 'removed');
    }
  };
  // why: a process of its own with no page: this is its housekeeping, not a read.
  const timers = [setInterval(sweep, SWEEP), setInterval(look, LOOK)];

  return {
    port: server.port ?? options.port,
    sweep,
    look,
    async stop() {
      stopping = true;
      ended.abort();
      setups?.stop();
      for (const timer of timers) clearInterval(timer);
      await Promise.allSettled(goodbyes);
      // why: a turn for the answer: whoever left hears where a key stays before their page closes.
      await Bun.sleep(0);
      for (const connection of [...connections]) connection.close(1001, 'the relay restarts');
      await Promise.all([...members.values()].map((member) => member.close(1001, 'restart')));
      members.clear();
      await server.stop(true);
      store.close();
    },
  };
};
