// A browser and a relay in memory, for the store's tests: time moves when a test says so, and
// every frame is in its hand.
import { expect } from 'bun:test';
import {
  type Box,
  type Call,
  type Push,
  type Session,
  type Snapshot,
  termFrame,
} from '@web/protocol';
import type { Host, Socket } from '../app/deck/store/browser';

export interface Asked {
  readonly id: number;
  readonly t: Call;
  readonly [field: string]: unknown;
}

export class FakeSocket implements Socket {
  binaryType = '';
  onopen: Socket['onopen'] = null;
  onmessage: Socket['onmessage'] = null;
  onclose: Socket['onclose'] = null;
  closed = false;
  readonly asked: Asked[] = [];
  readonly bytes: Uint8Array[] = [];

  constructor(readonly url: string) {}

  send(data: string | Uint8Array<ArrayBuffer>): void {
    if (typeof data === 'string') this.asked.push(JSON.parse(data));
    else this.bytes.push(data);
  }
  close(): void {
    this.closed = true;
  }

  /** The other end hung up, or the network did. */
  drop(code = 1006): void {
    this.onclose?.({ code });
  }
  push(push: Push): void {
    this.onmessage?.({ data: JSON.stringify(push) });
  }
  term(term: number, data: Uint8Array): void {
    this.onmessage?.({ data: termFrame(term, data).buffer });
  }
  last(name: Call): Asked | undefined {
    return this.asked.findLast((each) => each.t === name);
  }
  /** Answers the newest request of that name. */
  async answer(name: Call, out: unknown): Promise<void> {
    this.onmessage?.({ data: JSON.stringify({ re: this.last(name)?.id, ok: true, out }) });
    await settle();
  }
  async refuse(name: Call, code: string, message = code): Promise<void> {
    const error = { code, message };
    this.onmessage?.({ data: JSON.stringify({ re: this.last(name)?.id, ok: false, error }) });
    await settle();
  }
}

/** Lets promises that wait on nothing else run. */
export const settle = async (): Promise<void> => {
  for (let turn = 0; turn < 12; turn += 1) await Promise.resolve();
};

interface Timer {
  readonly at: number;
  readonly run: () => void;
}

export class FakeHost implements Host {
  time = Date.UTC(2026, 11, 25, 9);
  shown = true;
  network = true;
  readonly sockets: FakeSocket[] = [];
  readonly kept = new Map<string, string>();
  readonly posted: { readonly url: URL; readonly token: string; readonly size: number }[] = [];
  /** What a posted part is answered; one that throws is a network that is gone. */
  onPost: (url: URL) => unknown = () => ({ id: 'u1', at: 0, path: null });
  readonly #timers = new Set<Timer>();
  readonly #wakes = new Set<() => void>();
  readonly #sights = new Set<() => void>();

  get socket(): FakeSocket {
    const socket = this.sockets.at(-1);
    if (socket === undefined) expect.unreachable('no socket was opened');
    return socket;
  }
  connect(url: string): FakeSocket {
    const socket = new FakeSocket(url);
    this.sockets.push(socket);
    return socket;
  }
  async post(url: string, init: Parameters<Host['post']>[1]): Promise<unknown> {
    this.posted.push({ url: new URL(url), token: init.token, size: init.body.size });
    return this.onPost(new URL(url));
  }
  now(): number {
    return this.time;
  }
  /** Handed on by itself, as the browser's may be. */
  online = (): boolean => this.network;
  later(run: () => void, ms: number): () => void {
    const timer = { at: this.time + ms, run };
    this.#timers.add(timer);
    return () => void this.#timers.delete(timer);
  }
  random(): number {
    return 1;
  }
  visible(): boolean {
    return this.shown;
  }
  /** Its window has the focus. */
  worked = true;
  looked(): boolean {
    return this.shown && this.worked;
  }
  onWake(run: () => void): () => void {
    this.#wakes.add(run);
    return () => void this.#wakes.delete(run);
  }
  onVisible(run: () => void): () => void {
    this.#sights.add(run);
    return () => void this.#sights.delete(run);
  }
  read(key: string): string | null {
    return this.kept.get(key) ?? null;
  }
  write(key: string, value: string): void {
    this.kept.set(key, value);
  }
  forget(): void {
    this.kept.clear();
  }
  /** `gh:1`, unless a test says that it is somebody else, or that nobody knows. */
  here: string | undefined = 'gh:1';
  whoIsHere(): string | undefined {
    return this.here;
  }
  readonly #gone = new Map<() => void, string>();
  onGone(key: string, run: () => void): () => void {
    this.#gone.set(run, key);
    return () => void this.#gone.delete(run);
  }
  /** Another tab took this key away. */
  lose(key: string): void {
    for (const [run, of] of [...this.#gone]) if (of === key) run();
  }

  wake(): void {
    for (const run of [...this.#wakes]) run();
  }
  show(shown: boolean): void {
    this.shown = shown;
    for (const run of [...this.#sights]) run();
  }
  get listeners(): number {
    return this.#wakes.size + this.#sights.size + this.#gone.size;
  }
  /** Time passes; what was due happens in its order. */
  async pass(ms: number): Promise<void> {
    const until = this.time + ms;
    for (;;) {
      const due = [...this.#timers].filter((each) => each.at <= until);
      const next = due.toSorted((a, b) => a.at - b.at)[0];
      if (next === undefined) break;
      this.#timers.delete(next);
      this.time = Math.max(this.time, next.at);
      next.run();
      await settle();
    }
    this.time = until;
  }
}

export const aBox = (id: string, more: Partial<Box> = {}): Box => ({
  id,
  name: id,
  host: '203.0.113.7',
  port: 22,
  user: 'root',
  state: 'online',
  order: 0,
  limit: 2,
  setup: [],
  care: { alerts: [] },
  ...more,
});

export const aSession = (id: string, box: string, more: Partial<Session> = {}): Session => ({
  id,
  box,
  kind: 'lol',
  beside: null,
  external: false,
  dir: '/home/me/workspace/acme/shop',
  name: 'acme/shop',
  state: 'working',
  goal: '/goal sell more',
  percent: 40,
  eta: { seconds: 600, range: null },
  startedAt: 1,
  changedAt: 1,
  todo: { done: 1, total: 3 },
  prs: [],
  tokens: 0,
  costUsd: null,
  costEstimated: false,
  model: null,
  ask: null,
  unseen: false,
  ...more,
});

export const aSnapshot = (more: Partial<Snapshot> = {}): Snapshot => ({
  me: { uid: 'gh:1', login: 'ada', name: 'Ada', avatar: null },
  relay: { id: 'relay', name: 'home', version: '1.0.0' },
  boxes: [],
  sessions: [],
  providers: [],
  key: { publicKey: 'ssh-ed25519 AAAA', fingerprint: 'SHA256:x', source: 'made' },
  defaults: { model: null },
  ...more,
});
