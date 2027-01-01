// What the deck knows, over all relays: the one interface its pages are written against.
import type {
  Box,
  Call,
  Defaults,
  Input,
  KeptKeys,
  LinkEvent,
  Me,
  Millis,
  Output,
  Problem,
  Provider,
  RelayInfo,
  Sample,
  Session,
  SshKey,
  TodoItem,
  Vitals,
} from '@web/protocol';

/**
 * `<relay>/<id>`: two relays may use the same id. Every `Box.id`, `Session.id`, `Session.box` and
 * `Session.beside` in the deck is one, and `call` takes them back as they are.
 */
export type DeckId = string;

/**
 * `connecting`: not answered yet on this visit. `lost`: it did, and it is tried again.
 * `refused`: trying again does not help, `why()` says what does.
 */
export type RelayState = 'connecting' | 'online' | 'lost' | 'refused';

/** A relay as the hub keeps it. */
export interface HubRelay {
  readonly id: string;
  readonly name: string;
  /** Its origin: `https://relay.example.com`. */
  readonly address: string;
}

export interface RelayLink extends HubRelay {
  state(): RelayState;
  /** Set while it is lost or refused. */
  why(): Problem | undefined;
  /** When it last said something; `null`: never. */
  seenAt(): Millis | null;
  info(): RelayInfo | undefined;
  key(): SshKey | undefined;
  providers(): readonly Provider[];
  defaults(): Defaults | undefined;
  /** The last router sign-in that ended badly. */
  providerFailed(): { readonly url: string; readonly why: Problem } | undefined;
  /** Tries now, not at the next pause's end. */
  retry(): void;
  /** `why()` is `relay_changed`: another relay answers at its address, and it is the member's. */
  accept(): void;
}

export interface FollowSink {
  /**
   * What comes next begins at byte `from`: forget what you have. `todo` is the list as it stood
   * there. Not called when it goes on after a lost connection.
   */
  start(from: number, todo: readonly TodoItem[]): void;
  events(batch: {
    readonly from: number;
    readonly to: number;
    readonly events: readonly LinkEvent[];
  }): void;
  /** The relay will not give them: the session is gone. */
  failed?(why: Problem): void;
}

export interface TermSink {
  /** Attached, or attached anew after a lost connection: clear the screen, tmux draws it whole. */
  open(): void;
  /** `drawn` is to be called once these are on the screen: the relay goes by it on a slow line. */
  data(bytes: Uint8Array, drawn: () => void): void;
  /**
   * Over. `code`: it ended by itself, with that exit code. `why`: it was cut off, or never began.
   * With neither somebody closed it, or the relay is too old to say.
   */
  end(why?: Problem, code?: number): void;
}

export interface TermHandle {
  /** Dropped while there is no connection: keys typed into nothing must not run later. */
  write(data: string | Uint8Array): void;
  size(cols: number, rows: number): void;
  close(): void;
}

export interface Sending {
  /** Bytes that arrived. */
  readonly onProgress?: ((sent: number) => void) | undefined;
  readonly signal?: AbortSignal | undefined;
}

export interface Deck {
  /** `undefined` until the hub or the browser's own copy said it. */
  me(): Me | undefined;
  /** The hub answered on this visit, or could not be reached: `relays()` is as true as it gets. */
  ready(): boolean;
  /** Why it did not, as long as it has not on this visit. */
  hubWhy(): Problem | undefined;
  /** Asks it now, not at the next pause's end. */
  askHub(): Promise<void>;

  relays(): readonly RelayLink[];
  /** The relay of a `DeckId`, or by its own id. */
  relayOf(id: DeckId): RelayLink | undefined;
  /** Joins with the password, or again without one, and keeps it at the hub. */
  join(input: {
    readonly address: string;
    readonly password?: string;
    readonly name?: string;
  }): Promise<RelayLink>;
  rename(relay: string, name: string): Promise<void>;
  /**
   * Leaves it: what the relay holds of this member is deleted. `keysLeft` has the servers that may
   * let it in still, also when the hub then fails.
   */
  leave(relay: string): Promise<void>;
  /** Of every relay that was left on this visit, until `keysSeen`. */
  keysLeft(): readonly KeptKeys[];
  keysSeen(): void;
  /** Signing out: deletes what this browser keeps, and keeps nothing more until a reload. */
  forget(): void;
  /** Something here made the page fail: the next visit starts without it. */
  distrust(): void;

  /** By name, over all relays: never reorders because something else changed. */
  boxIds(): readonly DeckId[];
  box(id: DeckId): Box | undefined;
  /** Newer than `Box.vitals`: this is the one to show. */
  vitals(id: DeckId): Vitals | undefined;
  /** The last twenty minutes, oldest first; since the page is open on an old relay. */
  history(id: DeckId): readonly Sample[];
  /** Asks the relay for the part before this page was open. */
  loadHistory(id: DeckId): Promise<void>;
  /** Vitals of this box every 2 s until the returned function is called. */
  watch(id: DeckId): () => void;
  /**
   * This session is in front of whoever is here, until the returned function is called: no message
   * about it goes to their devices then.
   */
  look(session: DeckId): () => void;

  /**
   * Of one box, or all of them: its lols, then its own terminals, each oldest first. A shell that
   * was opened beside a lol is not among them, `beside` has it.
   */
  sessionIds(box?: DeckId): readonly DeckId[];
  session(id: DeckId): Session | undefined;
  /** The shells opened beside a session. */
  beside(id: DeckId): readonly DeckId[];
  /** What waits for a person, the longest wait first. */
  needs(): readonly DeckId[];

  /**
   * Asks a relay; `at` is its id or any `DeckId` on it. Ids go in and come out as `DeckId`.
   * Waits a few seconds for a lost connection, then rejects. Rejects with a `RelayError`.
   */
  call<C extends Call>(at: string, name: C, input: Input<C>): Promise<Output<C>>;
  /** A session's events, through lost connections, until the returned function is called. */
  follow(session: DeckId, sink: FollowSink): () => void;
  /** A terminal on a session, through lost connections, until it is closed. */
  terminal(
    session: DeckId,
    size: { readonly cols: number; readonly rows: number },
    sink: TermSink,
  ): TermHandle;
  /**
   * Puts a file on the session's box; answers the path to name it by. One that was given up
   * rejects with the code `cancelled`.
   */
  upload(session: DeckId, file: File, options?: Sending): Promise<string>;
  /**
   * Puts a file of this device at a path of a server, with the folders on the way; answers where it
   * was written. Rejects with `exists` when something has that name. With `seen`, the stamp that
   * `files.bytes` gave for the file there, it takes the place of that one, and rejects with `changed`
   * once it is another.
   */
  put(
    box: DeckId,
    path: string,
    file: File,
    options?: Sending & { readonly seen?: string | undefined },
  ): Promise<string>;

  /** Ticks every second while the page is visible: ages and countdowns read it. */
  now(): Millis;
}
