// One relay, one WebSocket: signs in, keeps it alive, comes back by itself. Knows the protocol's
// frames and nothing of what they mean to the page. No Solid in here.
import {
  type Call,
  type Input,
  type Output,
  PROTOCOL,
  type Problem,
  type Push,
  type RelayInfo,
  readTermFrame,
  type Snapshot,
  termFrame,
} from '@web/protocol';
import type { Host, Socket } from './browser';
import { problemOf, relayError } from './error';
import { answerTo, type Frame, readFrame } from './frames';
import type { RelayState } from './types';

/** What the hub gives for one relay. */
export interface Access {
  readonly token: string;
  readonly expiresAt: number;
  readonly notify: string;
}

/** The connection's own refusals; `words` turns them into sentences. */
export type OwnCode =
  | 'unreachable'
  | 'no_network'
  | 'interrupted'
  | 'offline'
  | 'bad_answer'
  | 'relay_changed';

export interface ConnectionEvents {
  state(state: RelayState, why?: Problem): void;
  /** Signed in, for the first time or again. */
  snapshot(snapshot: Snapshot): void;
  push(push: Push): void;
  term(term: number, data: Uint8Array): void;
}

export interface ConnectionInput {
  /** `https://relay.example.com` */
  readonly address: string;
  readonly host: Host;
  /** A fresh one each time it is asked. */
  readonly access: () => Promise<Access>;
  readonly words: (code: OwnCode) => Problem;
  /** Asked before anything the relay says is taken: why it is not let in, if it is not. */
  readonly admits: (relay: RelayInfo) => Problem | undefined;
  readonly on: ConnectionEvents;
}

/** Trying again does not help until somebody does something. */
const FINAL: ReadonlySet<string> = new Set([
  'not_member',
  'bad_password',
  'old_page',
  'old_relay',
  'relay_changed',
]);

/** The relay's close code for a token that is no good, or ran out. */
const CLOSED_FOR_TOKEN = 4401;

const FIRST_PAUSE_MS = 500;
const LONGEST_PAUSE_MS = 30_000;
/** How long a request waits for a lost connection before it gives up. */
const QUEUE_MS = 8000;
/** The token is changed this long before it runs out. */
const RENEW_BEFORE_MS = 5 * 60_000;
const RENEW_SOONEST_MS = 30_000;
/** Silent this long, a connection is asked whether it is still there; that long it may take. */
const SILENT_MS = 45_000;
const PROBE_MS = 5000;
/** The same when somebody has just come back to it: they wait for the answer. */
const WAKE_PROBE_MS = 2500;
/** No answer yet: another one is dialled beside it, and either may speak for so long. */
const DOUBT_MS = 12_000;
/** A machine that is off says nothing at all: a connect is given up after this. */
const CONNECT_MS = 15_000;

interface Waiting {
  readonly name: Call;
  readonly input: object;
  readonly resolve: (out: never) => void;
  readonly reject: (error: Error) => void;
  giveUp?: (() => void) | undefined;
}

export class Connection {
  readonly #in: ConnectionInput;
  #socket: Socket | undefined;
  /** Dialled while the other is silent, which may only be slow: the first that answers stays. */
  #spare: Socket | undefined;
  #access: Access | undefined;
  #password: string | undefined;
  #state: RelayState = 'connecting';
  #asked = 0;
  #tries = 0;
  #heardAt = 0;
  #stopped = false;
  readonly #open = new Map<number, Waiting>();
  readonly #queue: Waiting[] = [];
  #cancelRetry: (() => void) | undefined;
  #cancelRenew: (() => void) | undefined;
  #cancelProbe: (() => void) | undefined;

  constructor(input: ConnectionInput) {
    this.#in = input;
  }

  get online(): boolean {
    return this.#state === 'online';
  }

  /** `access` when the hub has just given one. */
  start(how: { readonly password?: string | undefined; readonly access?: Access } = {}): void {
    if (this.#stopped) return;
    if (how.password !== undefined) this.#password = how.password;
    if (how.access !== undefined) this.#access = how.access;
    this.#drop();
    this.#connect();
  }

  /** The network is back or somebody looks: now, not at the end of a pause. */
  wake(): void {
    if (this.#stopped || this.#state === 'refused') return;
    const silent = this.#in.host.now() - this.#heardAt;
    this.#tries = 0;
    if (this.#state === 'online') {
      if (silent <= SILENT_MS + PROBE_MS) {
        this.#probe(WAKE_PROBE_MS);
        return;
      }
      // Silent for longer than the timers allow: they slept, and the connection with them.
      this.#become('connecting');
    } else if (this.#cancelRetry === undefined && silent <= CONNECT_MS) {
      return;
    }
    this.#drop();
    this.#connect();
  }

  stop(): void {
    this.#stopped = true;
    this.#drop();
    for (const waiting of this.#queue.splice(0)) this.#refuse(waiting, 'offline');
  }

  call<C extends Call>(name: C, input: Input<C>): Promise<Output<C>> {
    return new Promise<Output<C>>((resolve, reject) => {
      const waiting: Waiting = { name, input, resolve: resolve as (out: never) => void, reject };
      if (this.#stopped || this.#state === 'refused') {
        this.#refuse(waiting, 'offline');
      } else if (this.#state === 'online') {
        this.#send(waiting);
      } else {
        this.#queue.push(waiting);
        waiting.giveUp = this.#in.host.later(() => {
          this.#queue.splice(this.#queue.indexOf(waiting), 1);
          this.#refuse(waiting, 'offline');
        }, QUEUE_MS);
      }
    });
  }

  /** Bytes for a terminal; dropped while there is no connection. */
  sendTerm(term: number, data: Uint8Array): void {
    if (this.online) this.#socket?.send(termFrame(term, data));
  }

  /** A token for a request beside the socket. */
  async token(): Promise<string> {
    const now = this.#in.host.now();
    if (this.#access === undefined || this.#access.expiresAt - now < RENEW_SOONEST_MS) {
      this.#access = await this.#in.access();
    }
    return this.#access.token;
  }

  #refuse(waiting: Waiting, code: OwnCode): void {
    waiting.giveUp?.();
    waiting.reject(relayError(this.#in.words(code)));
  }

  #become(state: RelayState, why?: Problem): void {
    this.#state = state;
    this.#in.on.state(state, why);
  }

  #connect(): void {
    this.#cancelRetry?.();
    this.#cancelRetry = undefined;
    this.#socket = this.#dial();
    this.#heardAt = this.#in.host.now();
    this.#watchdog(CONNECT_MS);
  }

  #dial(): Socket {
    const socket = this.#in.host.connect(`${this.#in.address.replace(/^http/, 'ws')}/ws`);
    socket.binaryType = 'arraybuffer';
    const mine = (): boolean => this.#socket === socket;
    const spare = (): boolean => this.#spare === socket;
    // Both at once: on a slow line each is a trip around the world.
    const token = this.token();
    token.catch((error: unknown) => {
      if (mine()) this.#lose(problemOf(error));
      else if (spare()) this.#dropSpare();
    });
    socket.onopen = () => {
      void token.then(
        () => {
          if (mine()) this.#hello(socket);
          else if (spare()) this.#helloBeside(socket);
        },
        () => undefined,
      );
    };
    socket.onmessage = (event) => {
      if (mine()) this.#hear(event.data);
      else if (spare()) this.#hearBeside(event.data);
    };
    socket.onclose = ({ code }) => {
      if (!mine() && !spare()) return;
      if (code === CLOSED_FOR_TOKEN) this.#access = undefined;
      // The other may still speak, unless there is no way for it either.
      if (spare() && this.#in.host.online()) this.#dropSpare();
      else this.#lose();
    };
    return socket;
  }

  /** Signed in beside the one that is silent, which goes on until this one has its answer. */
  #helloBeside(socket: Socket): void {
    this.#greet(
      socket,
      (snapshot) => {
        if (this.#in.admits(snapshot.relay) !== undefined) return this.#dropSpare();
        this.#change(socket);
        this.#welcome(snapshot);
      },
      () => this.#dropSpare(),
    );
  }

  /** The other one is in and this one still silent. */
  #change(socket: Socket): void {
    this.#spare = undefined;
    this.#become('connecting');
    this.#drop();
    this.#socket = socket;
    this.#heardAt = this.#in.host.now();
  }

  #dropSpare(): void {
    const spare = this.#spare;
    if (spare === undefined) return;
    this.#spare = undefined;
    spare.close();
    // It alone can have said hello: the other is in.
    for (const [id, { name }] of this.#open) if (name === 'hello') this.#open.delete(id);
  }

  #hello(socket: Socket): void {
    this.#greet(
      socket,
      (snapshot) => {
        const why = this.#in.admits(snapshot.relay);
        if (why === undefined) this.#welcome(snapshot);
        else this.#turnedAway(why);
      },
      (error) => this.#turnedAway(problemOf(error)),
    );
  }

  #greet(
    socket: Socket,
    resolve: (snapshot: Snapshot) => void,
    reject: (error: Error) => void,
  ): void {
    const access = this.#access;
    if (access === undefined) return;
    const input: Input<'hello'> = {
      protocol: PROTOCOL,
      token: access.token,
      notify: access.notify,
      ...(this.#password === undefined ? {} : { password: this.#password }),
    };
    this.#send({ name: 'hello', input, resolve: resolve as (out: never) => void, reject }, socket);
  }

  #welcome(snapshot: Snapshot): void {
    this.#tries = 0;
    this.#password = undefined;
    this.#cancelProbe?.();
    this.#cancelProbe = undefined;
    this.#state = 'online';
    this.#in.on.snapshot(snapshot);
    this.#in.on.state('online');
    this.#renewLater();
    this.#listen();
    for (const waiting of this.#queue.splice(0)) {
      waiting.giveUp?.();
      this.#send(waiting);
    }
  }

  #turnedAway(why: Problem): void {
    if (why.code === 'bad_token') this.#access = undefined;
    if (!FINAL.has(why.code)) {
      this.#lose(why);
      return;
    }
    this.#password = undefined;
    this.#drop();
    this.#become('refused', why);
    for (const waiting of this.#queue.splice(0)) {
      waiting.giveUp?.();
      waiting.reject(relayError(why));
    }
  }

  #send(waiting: Waiting, socket = this.#socket): void {
    this.#asked += 1;
    this.#open.set(this.#asked, waiting);
    socket?.send(JSON.stringify({ ...waiting.input, id: this.#asked, t: waiting.name }));
  }

  #hear(data: unknown): void {
    this.#heardAt = this.#in.host.now();
    this.#dropSpare();
    if (data instanceof ArrayBuffer) {
      const frame = readTermFrame(new Uint8Array(data));
      if (frame !== null && this.online) this.#in.on.term(frame.term, frame.data);
      return;
    }
    const frame = readFrame(String(data));
    if (frame === undefined) return;
    if (frame.is === 'push') {
      // Not from one that has not said yet who it is.
      if (this.online) this.#in.on.push(frame.push);
      return;
    }
    this.#settle(frame);
  }

  /** Of the one beside it nothing counts but the answer to its hello. */
  #hearBeside(data: unknown): void {
    const frame = data instanceof ArrayBuffer ? undefined : readFrame(String(data));
    if (frame?.is === 'answer') this.#settle(frame);
  }

  #settle(frame: Extract<Frame, { is: 'answer' }>): void {
    const waiting = this.#open.get(frame.re);
    if (waiting === undefined) return;
    this.#open.delete(frame.re);
    if (!frame.ok) {
      waiting.reject(relayError(frame.why ?? this.#in.words('bad_answer')));
      return;
    }
    const out = answerTo(waiting.name, frame.out);
    if (out === undefined) this.#refuse(waiting, 'bad_answer');
    else waiting.resolve(out as never);
  }

  /** Gone: whoever waits for an answer is told, and it is tried again after a pause. */
  #lose(why?: Problem): void {
    this.#drop();
    if (this.#stopped) return;
    const pause = Math.min(LONGEST_PAUSE_MS, FIRST_PAUSE_MS * 2 ** this.#tries);
    this.#tries += 1;
    this.#cancelRetry = this.#in.host.later(
      () => this.#connect(),
      pause / 2 + (pause / 2) * this.#in.host.random(),
    );
    const { host, words } = this.#in;
    this.#become('lost', why ?? words(host.online() ? 'unreachable' : 'no_network'));
  }

  #drop(): void {
    for (const cancel of [this.#cancelRetry, this.#cancelRenew, this.#cancelProbe]) cancel?.();
    this.#cancelRetry = undefined;
    this.#cancelRenew = undefined;
    this.#cancelProbe = undefined;
    this.#dropSpare();
    const socket = this.#socket;
    this.#socket = undefined;
    socket?.close();
    const open = [...this.#open.values()];
    this.#open.clear();
    for (const waiting of open) {
      // The hello has no caller; what became of it is said by the state.
      if (waiting.name !== 'hello') this.#refuse(waiting, 'interrupted');
    }
  }

  #renewLater(): void {
    const access = this.#access;
    if (access === undefined) return;
    const left = access.expiresAt - this.#in.host.now() - RENEW_BEFORE_MS;
    this.#cancelRenew = this.#in.host.later(
      () => void this.#renew(),
      Math.max(RENEW_SOONEST_MS, left),
    );
  }

  async #renew(): Promise<void> {
    try {
      this.#access = await this.#in.access();
      if (this.online) await this.call('renew', { token: this.#access.token });
    } catch {
      // The hub is away or the relay refused: the old token still works, and is changed later.
    }
    if (this.online) this.#renewLater();
  }

  /** A connection can die without a word: a laptop slept, a phone changed networks. */
  #listen(): void {
    this.#cancelProbe = this.#in.host.later(() => {
      this.#cancelProbe = undefined;
      if (this.#in.host.now() - this.#heardAt >= SILENT_MS) this.#probe(PROBE_MS);
      else this.#listen();
    }, SILENT_MS);
  }

  #probe(ms: number): void {
    const token = this.#access?.token;
    if (token === undefined || this.#spare !== undefined) return;
    this.#watchdog(ms, () => {
      this.#spare = this.#dial();
      this.#watchdog(DOUBT_MS);
    });
    void this.call('renew', { token }).then(
      () => {
        this.#cancelProbe?.();
        this.#listen();
      },
      () => undefined,
    );
  }

  #watchdog(ms: number, silent = (): void => this.#lose()): void {
    this.#cancelProbe?.();
    const since = this.#in.host.now();
    this.#cancelProbe = this.#in.host.later(() => {
      // Slow and alive: the answer waits behind what a terminal writes.
      if (this.#heardAt > since) this.#watchdog(ms, silent);
      else silent();
    }, ms);
  }
}
