// The WebSocket between page and relay, `wss://<relay>/ws`. Text frames are JSON: a request has an
// `id` and gets one answer with it as `re`; everything else is a push. Binary frames are terminals.
import type { LinkEvent, TodoItem } from './link';
import type {
  Box,
  ChangedFiles,
  Defaults,
  Dir,
  FileList,
  FileNames,
  FilePart,
  FoundLines,
  FoundPath,
  Me,
  Pr,
  Problem,
  Provider,
  Reclaim,
  RelayInfo,
  Sample,
  Session,
  SessionKind,
  Sort,
  SshKey,
  TextPart,
  Vitals,
} from './model';

export const PROTOCOL = 1;

export interface Snapshot {
  readonly me: Me;
  readonly relay: RelayInfo;
  readonly boxes: readonly Box[];
  readonly sessions: readonly Session[];
  readonly providers: readonly Provider[];
  readonly key: SshKey;
  readonly defaults: Defaults;
}

/** A server that could not be told that its member has left the relay, and how one signs in there. */
export interface KeptKeys extends Pick<Box, 'name' | 'host' | 'port' | 'user'> {
  /** Lines of its `authorized_keys`: whoever may sign in there takes them out. */
  readonly keys: readonly string[];
}

/** Each request: what the page sends, and what the relay answers. */
export interface Calls {
  /** The first frame of every connection. `password` joins; `notify` lets the relay send pushes. */
  hello: {
    in: {
      readonly protocol: number;
      readonly token: string;
      readonly password?: string;
      readonly notify?: string;
    };
    out: Snapshot;
  };
  /** A fresh hub token before the old one runs out. */
  renew: { in: { readonly token: string }; out: null };
  /**
   * Leaves the relay: its boxes, keys and providers here are deleted, and its keys taken off the
   * boxes. The answer has those that may let one of them in still; an older relay says `null`.
   */
  leave: { in: Record<never, never>; out: readonly KeptKeys[] | null };

  'box.add': {
    in: {
      readonly host: string;
      readonly port: number;
      readonly user: string;
      readonly name?: string;
      /** Used once, to put the member's key there. Never stored: see `OpenWith` of the relay. */
      readonly password?: string;
    };
    out: Box;
  };
  'box.edit': {
    in: {
      readonly box: string;
      readonly name?: string;
      readonly limit?: number;
      readonly order?: number;
    };
    out: Box;
  };
  'box.remove': { in: { readonly box: string }; out: null };
  /** Runs every setup step again. */
  'box.setup': { in: { readonly box: string }; out: null };
  'box.reconnect': {
    in: {
      readonly box: string;
      /** Used once, to put the member's key there. Never stored. */
      readonly password?: string;
      /** `Problem.seen`: the member says this is their server. Any other key is refused then. */
      readonly accept?: string;
    };
    out: null;
  };
  /** Vitals every 2 s while on, for the boxes named; every other box goes slow. */
  'box.watch': { in: { readonly boxes: readonly string[] }; out: null };
  /** What the relay saw of a box in the last 20 minutes, oldest first, at most 120 points. */
  'box.history': { in: { readonly box: string }; out: readonly Sample[] };
  'box.dirs': { in: { readonly box: string }; out: readonly Dir[] };
  /** Clones `org/repo` to `~/workspace/org/repo`. */
  'box.clone': { in: { readonly box: string; readonly repo: string }; out: Dir };
  /** What a folder holds. Paths are absolute, here and in the three calls after it. */
  'files.list': { in: { readonly box: string; readonly dir: string }; out: FileList };
  /** Of the repo the folder is in, at most 1000; none outside of one. */
  'files.changed': {
    in: { readonly box: string; readonly dir: string };
    out: ChangedFiles;
  };
  /**
   * Which of these paths, as a program printed them, are there: of each the first that is, in the
   * order they were given, else `null`. One that is not absolute (nor `~/…`) is looked for from each
   * of `dirs`, and from every folder above it up to the root of its repository. At most
   * `MOST_FIND_PATHS` and `MOST_FIND_DIRS`. An older relay does not know this call.
   */
  'files.find': {
    in: {
      readonly box: string;
      readonly dirs: readonly string[];
      readonly paths: readonly string[];
    };
    out: readonly (FoundPath | null)[];
  };
  /**
   * Every file under a folder, for a search by name: in a repository what git has or would take,
   * else all but what programs keep for themselves. Up to `MOST_NAMES`. An older relay does not know
   * this call.
   */
  'files.names': { in: { readonly box: string; readonly dir: string }; out: FileNames };
  /**
   * One file of text, up to `MAX_FILE_BYTES`. `stamp` stands for what was in it. Of a larger one
   * `near` asks for so much of it around that line, from 1, or for its end: then `part` says which
   * that is, and the stamp is of that alone: nothing is saved with it. Without `near` (an older relay
   * drops it) and beyond `MAX_LOOK_BYTES` it is refused with `too_big`.
   */
  'files.read': {
    in: { readonly box: string; readonly path: string; readonly near?: number | 'end' };
    out: { readonly text: string; readonly stamp: string; readonly part?: TextPart };
  };
  /**
   * A part of a file as it is, for what is no text: at most `MAX_PART_BYTES`, and nothing beyond
   * `MAX_LOOK_BYTES`. A `length` of 0 tells only how large it is. With the `stamp` of the first part
   * it is refused with `changed` once the file is another. The relay reads the parts of a page one
   * after the other, each when the last one is through. An older relay does not know this call.
   */
  'files.bytes': {
    in: {
      readonly box: string;
      readonly path: string;
      readonly at: number;
      readonly length: number;
      readonly stamp?: string | undefined;
    };
    out: FilePart;
  };
  /** Refused with `changed` when it is no more what `stamp` was given for: nothing is written. */
  'files.write': {
    in: {
      readonly box: string;
      readonly path: string;
      readonly text: string;
      readonly stamp: string;
    };
    /** `path`: what was written, another file where that is a link; an older relay does not say. */
    out: { readonly stamp: string; readonly path?: string };
  };
  /*
   * An older relay knows none of the calls from here to `repo.pr`.
   */
  /**
   * What the last commit has of a file, to be compared with what is there now: `null` where it has
   * none of that name. Of one that was renamed `path` is the name it had. As `files.read` it is for
   * text of up to `MAX_FILE_BYTES`.
   */
  'files.before': {
    in: { readonly box: string; readonly path: string };
    out: { readonly text: string | null };
  };
  /**
   * A new file with nothing in it, or a new folder, and the folders on the way there. Refused with
   * `exists` when that name is taken.
   */
  'files.make': {
    in: { readonly box: string; readonly path: string; readonly kind: 'file' | 'dir' };
    out: null;
  };
  /** Another name, another folder, or both; made as above, and refused with `exists` as well. */
  'files.move': {
    in: { readonly box: string; readonly from: string; readonly to: string };
    out: null;
  };
  /**
   * For good: a folder with all that is in it, of a link the link alone. Refused with `not_allowed`
   * for what holds more than a person means: `/`, their home and what it is in, a repository, a disk;
   * with `changed` when it is no longer of the `kind` that they were asked about, or was last written
   * at another time than `seen`, the `at` that git's list had.
   */
  'files.delete': {
    in: {
      readonly box: string;
      readonly path: string;
      readonly kind: 'file' | 'dir';
      readonly seen?: number;
    };
    out: null;
  };
  /**
   * Asked by a page of before 1.18 alone: who wants a file back tells lol.
   * As the last commit has it. What was changed in it since is lost, so it is only done to what the
   * person has seen, and else refused with `changed`: `seen` is the `stamp` of its text, or the `at`
   * that git's list had, or null for a file that is gone, in the folder and by git's own word. What is
   * staged and is neither that text nor the last commit's (`isStagedApart`) is lost as well, so that
   * is refused with `changed` until `isStagedToo` says that the person was told.
   */
  'files.restore': {
    in: {
      readonly box: string;
      readonly path: string;
      readonly seen: string | number | null;
      readonly isStagedToo?: boolean;
    };
    out: null;
  };
  /**
   * The lines under a folder that have `text`, of the files `files.names` tells of that are text. Up
   * to `MOST_LINES`. Refused with `invalid` when it is to be a pattern and is none.
   */
  'files.search': {
    in: {
      readonly box: string;
      readonly dir: string;
      readonly text: string;
      /** Capitals count. */
      readonly isCase?: boolean | undefined;
      /** Not inside of a longer word. */
      readonly isWord?: boolean | undefined;
      /** A regular expression, as ripgrep reads them. */
      readonly isPattern?: boolean | undefined;
    };
    out: FoundLines;
  };
  /**
   * The pull request of the branch that is checked out where this folder is, as `gh` on the server
   * tells it: `null` when there is none, and also when `gh` cannot say. It asks GitHub each time.
   * Refused with `changed` when `branch` is not the one that is checked out by then.
   */
  'repo.pr': {
    in: { readonly box: string; readonly dir: string; readonly branch: string };
    out: Pr | null;
  };
  /** What could be freed. */
  'box.reclaim': { in: { readonly box: string }; out: readonly Reclaim[] };
  'box.clean': {
    in: { readonly box: string; readonly ids: readonly string[] };
    out: { readonly freed: number };
  };
  /** Signs `gh` in on a box: the code to type at the URL. The box's `github` step tells the end. */
  'box.github': {
    in: { readonly box: string };
    out: { readonly url: string; readonly code: string };
  };

  'session.start': {
    in: {
      readonly box: string;
      /** The whole path, or from home: `~`, `~/notes`. */
      readonly dir: string;
      /**
       * A session on this box: starts in the folder that one is in now, after every `cd`, as a split
       * does. `dir` counts where nobody can tell, as when that one is off the list, and on a relay
       * that does not know this. Where that folder is gone too it starts at home.
       */
      readonly like?: string;
      readonly kind: SessionKind;
      /** The first line, as typed at lol's prompt: `/goal …`, or a message. */
      readonly line?: string;
      readonly model?: string;
      /** A lol: this shell is closed with it. A shell here stands for the lol it is beside, if any. */
      readonly beside?: string;
    };
    out: Session;
  };
  /** Follows a lol session: `events` pushes from byte `from` on; unset: the last part of it. */
  'session.open': {
    in: { readonly session: string; readonly from?: number };
    out: {
      readonly from: number;
      /** The list as it stood before `from`; empty when there was none. */
      readonly todo: readonly TodoItem[];
    };
  };
  'session.leave': { in: { readonly session: string }; out: null };
  /** Events that end before byte `before`, one page of them. */
  'session.earlier': {
    in: { readonly session: string; readonly before: number };
    out: { readonly from: number; readonly events: readonly LinkEvent[] };
  };
  'session.say': { in: { readonly session: string; readonly text: string }; out: null };
  'session.esc': { in: { readonly session: string }; out: null };
  /** One index per question. */
  'session.answer': {
    in: { readonly session: string; readonly picks: readonly number[] };
    out: null;
  };
  /** `/clear`: a new session of lol in the same place. */
  'session.reset': { in: { readonly session: string }; out: null };
  /** Goes on with one whose lol is gone; a queued one starts now, over the box's limit. */
  'session.resume': { in: { readonly session: string }; out: Session };
  'session.seen': { in: { readonly session: string }; out: null };
  /**
   * All that somebody has in front of them on this page now, none while they are elsewhere: about
   * these no message goes to their devices. Until a page says it, what it has open counts.
   */
  'session.look': { in: { readonly sessions: readonly string[] }; out: null };
  /**
   * Ends it and takes it off the list. A queued one is dropped. One that is `external` is ended only
   * with the `startedAt` of the one somebody meant: its id is made of its name, and another one may
   * have that by now. That one is left alone, and so is one closed without it: `not_ours`.
   */
  'session.close': {
    in: { readonly session: string; readonly startedAt?: number | undefined };
    out: null;
  };

  /**
   * Attaches a terminal to a session's tmux. Its number heads the binary frames both ways. All of a
   * box share its SSH connection; where the server takes no more on one (sshd: ten), the relay opens
   * another. Refused with `too_many` when the member has 32 open on all pages, and with `busy` when
   * the server is full: closing one makes room for the next.
   */
  'term.open': {
    in: { readonly session: string; readonly cols: number; readonly rows: number };
    out: { readonly term: number };
  };
  'term.size': {
    in: { readonly term: number; readonly cols: number; readonly rows: number };
    out: null;
  };
  /**
   * How many bytes of this terminal's output the page has drawn since it opened, all together:
   * told for the first ones and then every 32 KB. The relay sends only so far ahead of it, and when
   * somebody types into a flood and would wait long to see it, the screen as it is by now in place
   * of the old output. A page that never tells is not held; a relay that does not know the call
   * refuses it, and the page stops telling.
   */
  'term.seen': { in: { readonly term: number; readonly bytes: number }; out: null };
  'term.close': { in: { readonly term: number }; out: null };

  'provider.set': {
    in: {
      readonly name: string;
      readonly url: string;
      /** Unset: the one it has stays. */
      readonly key?: string;
      readonly sort?: Sort;
    };
    out: Provider;
  };
  'provider.remove': { in: { readonly name: string }; out: null };
  /** Signs in to a router (RFC 8628): approve at `url`; a `provider` push tells the end. */
  'provider.connect': {
    in: { readonly url: string; readonly name?: string };
    out: { readonly url: string; readonly code: string; readonly expiresAt: number };
  };
  'provider.models': {
    in: Record<never, never>;
    out: readonly { readonly ref: string; readonly name: string }[];
  };
  'defaults.set': { in: { readonly model: string | null }; out: Defaults };

  /** The member's own private key, in place of the relay's. */
  'key.set': { in: { readonly privateKey: string; readonly passphrase?: string }; out: SshKey };
  'key.make': { in: Record<never, never>; out: SshKey };
  /**
   * Drops the key before it, which is kept for each box with an `oldKeyUntil`: `box` pushes say that
   * none has it any more. An older relay does not know this call, and keeps none.
   */
  'key.forget': { in: Record<never, never>; out: null };
}

export type Call = keyof Calls;
export type Input<C extends Call> = Calls[C]['in'];
export type Output<C extends Call> = Calls[C]['out'];

export type Request = {
  [C in Call]: { readonly id: number; readonly t: C } & Input<C>;
}[Call];

export type Answer =
  | { readonly re: number; readonly ok: true; readonly out: unknown }
  | { readonly re: number; readonly ok: false; readonly error: Problem };

/** Codes of `error` the page acts on; any other is shown as it is. */
export type KnownCode =
  /** Join with a password first. */
  | 'not_member'
  | 'bad_password'
  | 'bad_token'
  | 'old_page'
  | 'old_relay'
  | 'not_found'
  | 'offline'
  | 'invalid';

export type Push =
  | { readonly t: 'box'; readonly box: Box }
  | { readonly t: 'box.gone'; readonly box: string }
  /** Alone, as it comes every two seconds. */
  | { readonly t: 'vitals'; readonly box: string; readonly vitals: Vitals }
  | { readonly t: 'session'; readonly session: Session }
  | { readonly t: 'session.gone'; readonly session: string }
  | {
      readonly t: 'events';
      readonly session: string;
      /** Bytes of `events.jsonl` before and after `events`. */
      readonly from: number;
      readonly to: number;
      readonly events: readonly LinkEvent[];
    }
  | {
      readonly t: 'term.end';
      readonly term: number;
      /** What ran in it ended by itself, with this exit code: `exit`, Ctrl+D. The session goes too. */
      readonly code?: number;
      /**
       * It was cut off: with the code `offline` the session goes on there, and can be opened again
       * when the box is back. With neither, somebody closed it.
       */
      readonly why?: Problem;
    }
  | { readonly t: 'provider'; readonly provider: Provider }
  | { readonly t: 'provider.gone'; readonly name: string }
  | { readonly t: 'provider.failed'; readonly url: string; readonly why: Problem };

/**
 * `POST https://<relay>/upload?session=<id>&name=<file>&size=<all bytes>&at=<offset>[&id=<upload>]`
 * with `Authorization: Bearer <hub token>`: one part, at most `UPLOAD_PART_BYTES`, in order.
 * The first has no `id`; the answer names it. A part sent twice is answered, not written twice.
 * In parts, because a proxy limits how long one request may take and a phone sends slowly.
 *
 * With `box=<id>&path=<where>` in place of `session` and `name` it is a file of that server, with the
 * folders on the way; refused with `exists` when something has that name. `over=1&seen=<stamp>` says
 * that the person was asked about the file there, of which `files.bytes` gave that stamp: it takes the
 * place of that one alone, and is refused with `changed` when it is another by then. A relay of before
 * 1.18 misses the `name` and answers `invalid`, as an older one does for every call it does not know.
 */
export interface Uploaded {
  readonly id: string;
  /** Bytes the relay has: where the next part starts. */
  readonly at: number;
  /**
   * With the last part: from the session's directory, ready to be named as `@path`; of one for a path
   * where it was written, which is another one where that is a link.
   */
  readonly path: string | null;
}

export const UPLOAD_PART_BYTES = 1024 * 1024;

export const MAX_UPLOAD_BYTES = 25 * 1024 * 1024;
/** Of a file that is shown and saved here. */
export const MAX_FILE_BYTES = 256 * 1024;
/** What `files.read` gives for a file with nothing in it: one that `files.make` has just made. */
export const EMPTY_STAMP = 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855';
/** Of `files.bytes`: one part, and how far into a file a page can look. */
export const MAX_PART_BYTES = 256 * 1024;
export const MAX_LOOK_BYTES = 4 * 1024 ** 3;
/** Of `files.find`: what one line of a terminal has, and the folders it may mean. */
export const MOST_FIND_PATHS = 32;
export const MOST_FIND_DIRS = 4;
/** Of `files.names`. */
export const MOST_NAMES = 50_000;
/** Of `files.search`. */
export const MOST_LINES = 1000;

const TERM_HEAD = 4;

/** A terminal's bytes: its number as a big-endian uint32, then the data. */
export const termFrame = (term: number, data: Uint8Array): Uint8Array<ArrayBuffer> => {
  const frame = new Uint8Array(TERM_HEAD + data.length);
  new DataView(frame.buffer).setUint32(0, term);
  frame.set(data, TERM_HEAD);
  return frame;
};

/** `null` for a frame too short to have a number. */
export const readTermFrame = (
  frame: Uint8Array,
): { readonly term: number; readonly data: Uint8Array } | null => {
  if (frame.length < TERM_HEAD) return null;
  const view = new DataView(frame.buffer, frame.byteOffset, frame.byteLength);
  return { term: view.getUint32(0), data: frame.subarray(TERM_HEAD) };
};
