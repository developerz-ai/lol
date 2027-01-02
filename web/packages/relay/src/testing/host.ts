// A `BoxHost` that notes what it is asked and says what a test makes it say.
import type {
  Box,
  FilePart,
  FoundLines,
  LinkEvent,
  Pr,
  Session,
  SessionState,
  Vitals,
} from '@web/protocol';
import type { Files } from '../box/files';
import type {
  BoxEnv,
  BoxEvents,
  BoxHost,
  BoxSpec,
  EventSink,
  KeyPair,
  Ssh,
  StartSession,
  TermSink,
} from '../box/port';
import { refuse } from '../problem';

export interface FakeFlow {
  held: boolean;
  closed: boolean;
}

const flowOf = (state: FakeFlow) => ({
  pause: () => {
    state.held = true;
  },
  resume: () => {
    state.held = false;
  },
  close: () => {
    state.closed = true;
  },
});

export const vitals = (at: number): Vitals => ({
  at,
  cpu: 1,
  load: [0, 0, 0],
  mem: { used: 1, total: 2 },
  swap: { used: 0, total: 0 },
  disk: { used: 1, total: 2 },
  net: { rx: 0, tx: 0 },
  top: [],
});

export class FakeHost implements BoxHost {
  readonly calls: string[] = [];
  readonly list = new Map<string, Session>();
  readonly follows: (FakeFlow & { readonly session: string; readonly sink: EventSink })[] = [];
  readonly terms: (FakeFlow & {
    readonly session: string;
    readonly sink: TermSink;
    readonly typed: string[];
  })[] = [];
  state: Box['state'] = 'online';
  why: Box['why'];
  /** Whether the member's key of now signs in there. */
  knowsKey = true;
  token: string | null = null;
  /** Said by a terminal and a follow before the host's own answer is out. */
  early = '';
  spec: BoxSpec;

  /** Whether a channel is held open for whoever may ask. */
  expected = false;

  constructor(
    readonly env: BoxEnv,
    readonly events: BoxEvents,
  ) {
    this.spec = env.spec;
  }

  /** Signed in: a server that is still set up is as well. */
  private get isUp(): boolean {
    return this.state === 'online' || this.state === 'setup';
  }

  private note(call: string, ...args: unknown[]): void {
    this.calls.push([call, ...args.map((arg) => JSON.stringify(arg))].join(' '));
  }

  box(): Box {
    return {
      ...this.spec,
      state: this.state,
      ...(this.why === undefined ? {} : { why: this.why }),
      setup: [],
      care: { alerts: [] },
    };
  }

  sessions(): readonly Session[] {
    return [...this.list.values()];
  }

  /** Makes a session, or changes one, and tells the relay. */
  tell(number: number, state: SessionState, more: Partial<Session> = {}): Session {
    const session: Session = {
      id: `${this.spec.id}.${number}`,
      box: this.spec.id,
      kind: 'lol',
      beside: null,
      external: false,
      dir: '/home/me/workspace/acme/shop',
      name: 'acme/shop',
      state,
      goal: 'x',
      percent: null,
      eta: null,
      startedAt: 0,
      changedAt: 90 * 60_000,
      todo: { done: 0, total: 0 },
      prs: [],
      tokens: 0,
      costUsd: null,
      costEstimated: false,
      model: null,
      ask: null,
      unseen: false,
      ...more,
    };
    this.list.set(session.id, session);
    this.events.session(session);
    return session;
  }

  private has(session: string): void {
    if (!this.list.has(session)) throw refuse('not_found', 'This session is gone.');
  }

  open(given?: { readonly password?: string; readonly accept?: string }): void {
    this.note('open', given ?? null);
  }
  async close(): Promise<void> {
    this.note('close');
  }
  edit(spec: BoxSpec): void {
    this.spec = spec;
    this.note('edit', spec.name, spec.order, spec.limit);
  }
  expect(on: boolean): void {
    this.expected = on;
  }
  watch(on: boolean): void {
    this.note('watch', on);
  }
  setup(): void {
    this.note('setup');
  }
  syncProviders(): void {
    this.note('syncProviders');
  }
  async trust(key: KeyPair): Promise<void> {
    this.note('trust', key.publicKey);
    if (!this.isUp) throw refuse('offline', 'not connected');
  }
  async prove(): Promise<void> {
    if (!this.knowsKey) throw refuse('refused_key', 'The server does not accept your key.');
  }
  async distrust(publicKey: string, how: { readonly leaving: boolean }): Promise<void> {
    if (!this.isUp) throw refuse('offline', 'not connected');
    this.note('distrust', publicKey, how.leaving);
  }
  forgetOldKey(): void {
    this.note('forgetOldKey');
  }
  async githubToken(): Promise<string | null> {
    if (this.state !== 'online') throw refuse('offline', 'not connected');
    return this.token;
  }
  async dirs() {
    this.note('dirs');
    return [];
  }
  /** What `files.bytes` answers; a test puts its own here. */
  part = (_at: number, _length: number): FilePart | Promise<FilePart> => ({
    bytes: '',
    size: 0,
    stamp: '1-0',
  });
  readonly files: Files = {
    list: async (dir) => {
      this.note('files.list', dir);
      return { dir, entries: [], more: false };
    },
    changed: async (dir) => {
      this.note('files.changed', dir);
      return { files: [], more: false };
    },
    find: async (dirs, paths) => {
      this.note('files.find', dirs, paths);
      return paths.map(() => null);
    },
    names: async (dir) => {
      this.note('files.names', dir);
      return { names: [], more: false };
    },
    read: async (path, ...part) => {
      this.note('files.read', path, ...part.filter((each) => each !== undefined));
      return { text: '', stamp: '0'.repeat(64) };
    },
    bytes: async (path, { at, length }) => {
      this.note('files.bytes', path, at, length);
      return this.part(at, length);
    },
    write: async (path) => {
      this.note('files.write', path);
      return { stamp: '1'.repeat(64) };
    },
    before: async (path) => {
      this.note('files.before', path);
      return { text: null };
    },
    make: async (path, kind) => this.note('files.make', path, kind),
    move: async (from, to) => this.note('files.move', from, to),
    put: async (path, body, size, seen) => {
      const came = (await new Response(body).bytes()).length;
      this.note('files.put', path, came, size, ...(seen === undefined ? [] : [seen]));
      return { path };
    },
    delete: async (path, kind, seen) =>
      this.note('files.delete', path, kind, ...(seen === undefined ? [] : [seen])),
    restore: async (path, seen, isStagedToo) =>
      this.note('files.restore', path, seen, ...(isStagedToo === undefined ? [] : [isStagedToo])),
    search: async (dir, wanted) => {
      this.note('files.search', dir, wanted);
      return this.search();
    },
  };
  /** What `files.search` answers; a test puts its own here. */
  search = (): FoundLines | Promise<FoundLines> => ({ lines: [], more: false });
  async pr(dir: string, branch: string): Promise<Pr | null> {
    this.note('pr', dir, branch);
    return null;
  }
  async clone(repo: string) {
    this.note('clone', repo);
    return { path: `/w/${repo}`, name: repo, branch: 'main', usedAt: 0 };
  }
  async reclaim() {
    this.note('reclaim');
    return [];
  }
  async clean(ids: readonly string[]) {
    this.note('clean', ids);
    return { freed: 7 };
  }
  async github() {
    this.note('github');
    return { url: 'https://github.com/login/device', code: 'AB-CD' };
  }
  async start(input: StartSession): Promise<Session> {
    this.note('start', input);
    return this.tell(this.list.size + 1, 'starting', { kind: input.kind });
  }
  async say(session: string, text: string): Promise<void> {
    this.has(session);
    this.note('say', session, text);
  }
  async esc(session: string): Promise<void> {
    this.has(session);
    this.note('esc', session);
  }
  async answer(session: string, picks: readonly number[]): Promise<void> {
    this.has(session);
    this.note('answer', session, picks);
  }
  async reset(session: string): Promise<void> {
    this.has(session);
    this.note('reset', session);
  }
  async resume(session: string): Promise<Session> {
    this.has(session);
    this.note('resume', session);
    return this.tell(Number(session.split('.')[1]), 'starting');
  }
  seen(session: string): void {
    this.has(session);
    this.note('seen', session);
  }
  async end(session: string, startedAt?: number): Promise<void> {
    this.has(session);
    this.note('end', session, ...(startedAt === undefined ? [] : [startedAt]));
    this.list.delete(session);
    this.events.sessionGone(session);
  }
  async follow(session: string, from: number | undefined, sink: EventSink) {
    this.has(session);
    this.note('follow', session, from ?? null);
    const state = { held: false, closed: false, session, sink };
    this.follows.push(state);
    if (this.early !== '') sink.events(0, 1, [{ t: 'notice', text: this.early, at: 0 }]);
    return { ...flowOf(state), from: from ?? 10, todo: [] };
  }
  async earlier(session: string, before: number) {
    this.has(session);
    this.note('earlier', session, before);
    const events: readonly LinkEvent[] = [];
    return { from: 0, events };
  }
  async terminal(session: string, cols: number, rows: number, sink: TermSink) {
    this.has(session);
    this.note('terminal', session, cols, rows);
    const typed: string[] = [];
    const state = { held: false, closed: false, session, sink, typed };
    this.terms.push(state);
    if (this.early !== '') sink.data(new TextEncoder().encode(this.early));
    return {
      ...flowOf(state),
      write: (bytes: Uint8Array) => {
        typed.push(new TextDecoder().decode(bytes));
      },
      resize: (nextCols: number, nextRows: number) => this.note('resize', nextCols, nextRows),
      seen: (bytes: number) => this.note('seen', bytes),
    };
  }
  async upload(session: string, name: string, body: ReadableStream<Uint8Array>, size: number) {
    this.has(session);
    const came = (await new Response(body).bytes()).length;
    this.note('upload', session, name, came, size);
    return { path: `up/${name}` };
  }
}

export interface FakeSsh extends Ssh {
  readonly hosts: FakeHost[];
  /** The host of a box, the last one made for it. */
  at(box: string): FakeHost;
}

export const fakeSsh = (): FakeSsh => {
  const hosts: FakeHost[] = [];
  const brought = new Map<string, KeyPair>();
  let keys = 0;
  const key = (source: KeyPair['source'], privateKey: string): KeyPair => {
    keys += 1;
    return {
      publicKey: `ssh-ed25519 key${keys}`,
      fingerprint: `SHA256:${keys}`,
      source,
      privateKey,
    };
  };
  return {
    hosts,
    at(box) {
      const host = hosts.findLast((one) => one.env.spec.id === box);
      if (host === undefined) throw refuse('not_found', `no host was made for ${box}`);
      return host;
    },
    host(env, events) {
      const host = new FakeHost(env, events);
      hosts.push(host);
      return host;
    },
    makeKey: async () => key('made', `private ${keys + 1}`),
    readKey: async (privateKey) => {
      if (privateKey === 'broken') throw refuse('invalid', 'This is not a private key.');
      const pair = brought.get(privateKey) ?? key('brought', privateKey);
      brought.set(privateKey, pair);
      return pair;
    },
  };
};
