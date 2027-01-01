// The line between the relay (members, storage, the wire) and everything that touches SSH.
// The relay makes one `BoxHost` per member and box and calls it; the host calls `BoxEvents` back.
// A method that cannot do its work throws `refuse(code, message, fix?)` from ../problem: the page
// shows it as it is. `offline` while the box is not connected, `not_found` for a session it has not.
import type {
  Box,
  Defaults,
  Dir,
  LinkEvent,
  Pr,
  Push,
  Reclaim,
  Session,
  SessionKind,
  Sort,
  SshKey,
  TodoItem,
  Vitals,
} from '@web/protocol';
import type { Files } from './files';

/** What the relay stores of a box. */
export interface BoxSpec {
  /** `[a-z0-9]+`, unique on the relay. */
  readonly id: string;
  readonly name: string;
  readonly host: string;
  readonly port: number;
  readonly user: string;
  readonly order: number;
  readonly limit: number;
}

export interface KeyPair extends SshKey {
  /** OpenSSH format, without a passphrase. */
  readonly privateKey: string;
}

/** A provider with its key, for `~/.lol/config.toml`. */
export interface ProviderSecret {
  readonly name: string;
  readonly url: string;
  readonly key: string | null;
  readonly sort: Sort | null;
}

/** Text by name, kept over a restart of the relay, gone with the box. */
export interface Notes {
  get(name: string): string | null;
  /** `null` deletes it. */
  set(name: string, value: string | null): void;
  /** Every name that starts with `prefix`. */
  names(prefix: string): readonly string[];
}

/** What a host may ask of the relay. All of it is the box's own member's. */
export interface BoxEnv {
  readonly spec: BoxSpec;
  /** Whose box it is, `Me.uid`: what the boxes of one member may take together has a bound. */
  readonly member: string;
  /** Read at each use: the member may change them. */
  key(): KeyPair;
  /** The private key before it: tried first, `null` once the key of now has signed in there. */
  oldKey(): string | null;
  providers(): readonly ProviderSecret[];
  defaults(): Defaults;
  /** The pinned host key, the queue, what was seen, resumes, the last clean-up: the host's own. */
  readonly notes: Notes;
  /**
   * The address to connect to for `host`, asked before every connection: the relay resolves the
   * name and throws for an address nobody may reach through it. Never connect to the name itself.
   */
  dial(host: string): Promise<string>;
  /** A `gh` token from another box of this member, `null` when none is signed in. */
  githubToken(): Promise<string | null>;
}

/** What a host tells. The relay sends it to the member's pages, the latest one when they are slow. */
export interface BoxEvents {
  /** Connected, with a key: from here on `trust`, `prove` and `distrust` can be asked. */
  signedIn(): void;
  /** Anything of `BoxHost.box()` but vitals alone. */
  box(box: Box): void;
  vitals(vitals: Vitals): void;
  session(session: Session): void;
  sessionGone(id: string): void;
}

/** A subscription or a terminal that the relay can hold while a page is slow. */
export interface Flow {
  /** No more calls to the sink until `resume`, and no unbounded buffer behind it. */
  pause(): void;
  resume(): void;
  close(): void;
}

export interface EventSink {
  /** Bytes of `events.jsonl` before and after `events`. */
  events(from: number, to: number, events: readonly LinkEvent[]): void;
}

export interface Follow extends Flow {
  /** Where the first `events` starts. */
  readonly from: number;
  /** The todo list as it stood before `from`; empty when there was none or `from` is 0. */
  readonly todo: readonly TodoItem[];
}

/** What `term.end` says of the end. */
export type TermEnd = Omit<Extract<Push, { readonly t: 'term.end' }>, 't' | 'term'>;

export interface TermSink {
  data(bytes: Uint8Array): void;
  /** Once, and nothing after it. Not called for `Terminal.close()`. */
  end(how: TermEnd): void;
}

export interface Terminal extends Flow {
  write(bytes: Uint8Array): void;
  resize(cols: number, rows: number): void;
  /** The page has drawn so many of the bytes given to `data`, all together. */
  seen(bytes: number): void;
}

export interface StartSession {
  readonly dir: string;
  /** A session here whose folder of now is taken, `dir` when nobody can tell. */
  readonly like?: string;
  readonly kind: SessionKind;
  readonly line?: string;
  readonly model?: string;
  readonly beside?: string;
}

export interface OpenWith {
  /**
   * Used once, to put the member's key there, and never stored. Given before anybody said yes to
   * the host key it waits for that `accept`, in memory and for minutes.
   */
  readonly password?: string;
  /**
   * The fingerprint of the host key that is pinned, in the place of another or as the first one:
   * `Problem.seen` of a `host_key_changed`, after a person said yes. Any other key is refused as
   * before.
   */
  readonly accept?: string;
}

export interface BoxHost {
  /** The whole box as it is now, vitals too. */
  box(): Box;
  sessions(): readonly Session[];

  /**
   * Connects now, runs the setup steps that are not done, and stays connected: tries again with a
   * growing pause after a loss, and not by itself after a refusal. Also for a box that is offline
   * or refused. Returns at once; `BoxEvents.box` tells the rest. With something given it is one
   * attempt: see `OpenWith`.
   */
  open(given?: OpenWith): void;
  /** Lets go. What runs on the box goes on. */
  close(): Promise<void>;
  /** The name, the place or the limit changed. */
  edit(spec: BoxSpec): void;
  /** Vitals every 2 s while on, else slow. */
  watch(on: boolean): void;
  /** While somebody may ask something of it a channel is open for that, so it has one way to go. */
  expect(on: boolean): void;
  /** Every setup step again. */
  setup(): void;
  /** The providers changed: write them there, now or when it is back. */
  syncProviders(): void;
  /** Puts a public key there with the connection it has. */
  trust(key: KeyPair): Promise<void>;
  /** Signs in once more, with the member's key of now and no other. Throws when that does not work. */
  prove(): Promise<void>;
  /**
   * Takes this key (the text of `SshKey.publicKey`) out of `authorized_keys` there.
   * `leaving: false`: another key of the member has taken its place. That one signs in for it and
   * has to be in the file. Else, and when it is the very same key, it refuses and nothing is removed.
   * `leaving: true`: the member goes, and so does the key, also when it is the only one. Whatever
   * else was asked of the server is cut off for that: only `close` comes after it.
   * One that is not connected refuses it, also when the relay was never in: its member may have
   * put the key there by hand.
   */
  distrust(publicKey: string, how: { readonly leaving: boolean }): Promise<void>;
  /** `BoxEnv.oldKey` is deleted: a sign-in with it that is under way ends. */
  forgetOldKey(): void;
  githubToken(): Promise<string | null>;

  dirs(): Promise<readonly Dir[]>;
  clone(repo: string): Promise<Dir>;
  readonly files: Files;
  /**
   * The pull request of the branch checked out there; `null` when there is none, or `gh` cannot say.
   * Refused with `changed` when that is not `branch`.
   */
  pr(dir: string, branch: string): Promise<Pr | null>;
  reclaim(): Promise<readonly Reclaim[]>;
  clean(ids: readonly string[]): Promise<{ readonly freed: number }>;
  github(): Promise<{ readonly url: string; readonly code: string }>;

  /** The id of a session is `<box id>.<anything without a dot>`: it names its box. */
  start(input: StartSession): Promise<Session>;
  say(session: string, text: string): Promise<void>;
  esc(session: string): Promise<void>;
  answer(session: string, picks: readonly number[]): Promise<void>;
  reset(session: string): Promise<void>;
  resume(session: string): Promise<Session>;
  seen(session: string): void;
  /** `startedAt`: which one is meant, of those that are not ours. */
  end(session: string, startedAt?: number): Promise<void>;
  /** From byte `from` on; unset: the last part of it. */
  follow(session: string, from: number | undefined, sink: EventSink): Promise<Follow>;
  earlier(
    session: string,
    before: number,
  ): Promise<{ readonly from: number; readonly events: readonly LinkEvent[] }>;

  terminal(session: string, cols: number, rows: number, sink: TermSink): Promise<Terminal>;
  /** Writes the file where the session's agent can read it; the path from its directory. */
  upload(
    session: string,
    name: string,
    body: ReadableStream<Uint8Array>,
    /** Of the whole file: it goes on as it comes, and is nowhere kept. */
    size: number,
  ): Promise<{ readonly path: string }>;
}

/** What `box` gives the relay: `src/box/index.ts` exports one as `ssh`. */
export interface Ssh {
  host(env: BoxEnv, events: BoxEvents): BoxHost;
  makeKey(): Promise<KeyPair>;
  /** Reads a member's own private key; throws `refuse('invalid', …)` with what is wrong. */
  readKey(privateKey: string, passphrase?: string): Promise<KeyPair>;
}
