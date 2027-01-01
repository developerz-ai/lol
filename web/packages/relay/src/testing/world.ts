// A relay on 127.0.0.1 with fake servers, a hub of its own, and pages to talk to it.
import type { Call, Input, Output, Problem, Push } from '@web/protocol';
import { readTermFrame, termFrame } from '@web/protocol';
import type { Notice, Sent } from '../notify';
import { refuse } from '../problem';
import type { Fetch } from '../providers/models';
import { type Relay, startRelay } from '../server';
import { Store } from '../store/store';
import { hubVerifier } from '../token';
import { type FakeSsh, fakeSsh } from './host';
import { HUB, makeHub, RELAY, type TestHub } from './hub';

export const PASSWORD = 'open sesame';

export class TestPage {
  readonly pushes: Push[] = [];
  readonly terms = new Map<number, string>();
  /** Everything in the order it came: answers as `re`, pushes as their `t`, terminals as `bytes`. */
  readonly order: string[] = [];
  closed: { readonly code: number; readonly reason: string } | null = null;
  private readonly answers = new Map<number, (answer: { ok: boolean }) => void>();
  private readonly waiting = new Set<() => void>();
  private asked = 0;

  constructor(readonly socket: WebSocket) {
    socket.binaryType = 'arraybuffer';
    socket.addEventListener('message', ({ data }) => {
      this.take(data);
      this.moved();
    });
    socket.addEventListener('close', ({ code, reason }) => {
      this.closed = { code, reason };
      this.moved();
    });
  }

  private moved(): void {
    for (const check of [...this.waiting]) check();
  }

  private take(data: unknown): void {
    if (typeof data !== 'string') {
      const frame = readTermFrame(new Uint8Array(data as ArrayBuffer));
      if (frame === null) return;
      this.order.push('bytes');
      const text = new TextDecoder().decode(frame.data);
      this.terms.set(frame.term, (this.terms.get(frame.term) ?? '') + text);
      return;
    }
    const frame = JSON.parse(data);
    if ('re' in frame) {
      this.order.push('re');
      this.answers.get(frame.re)?.(frame);
    } else {
      this.order.push(frame.t);
      this.pushes.push(frame);
    }
  }

  /** Resolves when `check` holds: looked at again with every frame. */
  until(check: () => boolean): Promise<void> {
    if (check()) return Promise.resolve();
    return new Promise((resolve) => {
      const again = () => {
        if (!check()) return;
        this.waiting.delete(again);
        resolve();
      };
      this.waiting.add(again);
    });
  }

  raw(frame: unknown): void {
    this.socket.send(typeof frame === 'string' ? frame : JSON.stringify(frame));
  }

  type(term: number, text: string): void {
    this.socket.send(termFrame(term, new TextEncoder().encode(text)));
  }

  private send(t: string, input: object): Promise<{ ok: boolean; out?: unknown; error?: Problem }> {
    this.asked += 1;
    const id = this.asked;
    return new Promise((resolve) => {
      this.answers.set(id, resolve);
      this.raw({ id, t, ...input });
    });
  }

  async ask<C extends Call>(t: C, input: Input<C>): Promise<Output<C>> {
    const answer = await this.send(t, input);
    if (!answer.ok) throw refuse(answer.error?.code ?? '', `${t}: ${answer.error?.message}`);
    return answer.out as Output<C>;
  }

  /** The refusal of a request that must not go through. */
  async refused(t: string, input: object): Promise<Problem> {
    const answer = await this.send(t, input);
    return answer.error ?? { code: 'ok', message: JSON.stringify(answer.out) };
  }

  of<T extends Push['t']>(t: T): Extract<Push, { t: T }>[] {
    return this.pushes.filter((push): push is Extract<Push, { t: T }> => push.t === t);
  }
}

export interface World extends AsyncDisposable {
  readonly relay: Relay;
  readonly store: Store;
  readonly ssh: FakeSsh;
  readonly hub: TestHub;
  readonly clock: { now: number };
  readonly notices: { readonly token: string; readonly notice: Notice }[];
  notifies: Sent;
  readonly logs: string[];
  readonly url: string;
  /** A socket that said nothing yet. */
  connect(headers?: Record<string, string>): Promise<TestPage>;
  /** A page signed in as this user, joined when it is the first time. */
  page(user?: number, more?: Partial<Input<'hello'>>): Promise<TestPage>;
  token(user: number, claims?: Record<string, unknown>): Promise<string>;
}

export interface WorldOptions {
  readonly fetch?: Fetch;
  readonly store?: Store;
  readonly proxies?: number;
  /** The socket file for `relay setup`. */
  readonly console?: string;
  readonly isOnTrial?: () => boolean;
}

export const makeWorld = async (options: WorldOptions = {}): Promise<World> => {
  const clock = { now: 1_800_000_000_000 };
  const now = () => clock.now;
  const hub = await makeHub(now);
  const store = options.store ?? Store.open(':memory:', 'a secret that is long enough for this');
  const ssh = fakeSsh();
  const notices: World['notices'] = [];
  const logs: string[] = [];
  const relay = startRelay({
    store,
    ssh,
    verifier: hubVerifier({ hub: HUB, audience: RELAY, now, fetch: hub.fetch }),
    notifier: {
      send: async (_uid, token, notice) => {
        notices.push({ token, notice });
        return world.notifies;
      },
    },
    dial: async (host) => host,
    password: PASSWORD,
    info: { id: 'r1', name: 'relay.example.com', version: 'test' },
    hub: HUB,
    hostname: '127.0.0.1',
    port: 0,
    proxies: options.proxies ?? 1,
    ...(options.console === undefined ? {} : { console: options.console }),
    isOnTrial: options.isOnTrial ?? (() => false),
    fetch: options.fetch ?? (async () => Response.json({ data: [{ id: 'm1' }] })),
    now,
    sleep: async () => {},
    log: (line, thrown) => logs.push(`${line} ${thrown ?? ''}`.trim()),
  });
  const url = `127.0.0.1:${relay.port}`;
  const token = (user: number, claims = {}) =>
    hub.token({ sub: `gh:${user}`, login: `user${user}`, name: `User ${user}`, ...claims });
  const world: World = {
    relay,
    store,
    ssh,
    hub,
    clock,
    notices,
    notifies: 'sent',
    logs,
    url,
    token,
    async connect(headers = {}) {
      // Bun's own: a client says its headers, which the DOM's type does not know.
      const options = { headers: { origin: HUB, ...headers } } as unknown as string[];
      const socket = new WebSocket(`ws://${url}/ws`, options);
      await new Promise<void>((resolve, reject) => {
        socket.addEventListener('open', () => resolve());
        socket.addEventListener('close', ({ code }) => reject(refuse('closed', `closed ${code}`)));
      });
      return new TestPage(socket);
    },
    async page(user = 1, more = {}) {
      const page = await world.connect();
      await page.ask('hello', {
        protocol: 1,
        token: await token(user),
        password: PASSWORD,
        ...more,
      });
      return page;
    },
    async [Symbol.asyncDispose]() {
      await relay.stop();
    },
  };
  return world;
};
