// What the relay knows and the page shows: boxes, their vitals, the sessions on them.

/** Milliseconds since the epoch. */
export type Millis = number;

export interface Me {
  /** `gh:<GitHub user id>`: stays when a login is renamed. */
  readonly uid: string;
  readonly login: string;
  readonly name: string;
  readonly avatar: string | null;
}

export interface RelayInfo {
  readonly id: string;
  readonly name: string;
  readonly version: string;
  /**
   * When a member's SSH key is replaced: so many days it keeps the one before it for a server that
   * is away, to put the new one there. Unset by an older relay, on which that is done by hand.
   */
  readonly oldKeyDays?: number;
}

/** Used and total bytes. */
export interface Meter {
  readonly used: number;
  readonly total: number;
}

export interface Proc {
  readonly pid: number;
  readonly name: string;
  /** Percent of the whole machine, 0–100. */
  readonly cpu: number;
  /** Bytes. */
  readonly mem: number;
}

export interface Vitals {
  readonly at: Millis;
  /** Percent of all cores, 0–100. */
  readonly cpu: number;
  readonly load: readonly [number, number, number];
  readonly mem: Meter;
  readonly swap: Meter;
  /** The filesystem of `~/workspace`. */
  readonly disk: Meter;
  /** Bytes a second. */
  readonly net: { readonly rx: number; readonly tx: number };
  /** The processes that use the most, at most five. */
  readonly top: readonly Proc[];
}

/** One point of a box's recent past, for its lines. */
export interface Sample {
  readonly at: Millis;
  /** Percent, 0–100. */
  readonly cpu: number;
  readonly mem: number;
  /** Bytes a second. */
  readonly rx: number;
  readonly tx: number;
}

export interface Cpu {
  /** As it calls itself: `AMD Ryzen 7 5700U with Radeon Graphics`. */
  readonly model: string;
  /** Those that are there; `threads` is what they do at a time. */
  readonly cores: number;
  readonly threads: number;
  /** The most it runs at, `null` when it does not say. */
  readonly mhz: number | null;
}

export interface Facts {
  readonly hostname: string;
  readonly os: string;
  readonly arch: string;
  readonly cores: number;
  /** Not told by a relay from before 2026-12-27, nor by a server that does not know it. */
  readonly cpu?: Cpu;
  readonly ram: number;
  readonly disk: number;
  readonly bootedAt: Millis;
  readonly sudo: boolean;
  readonly docker: boolean;
  /** Version of lol, `null` where there is none. */
  readonly lol: string | null;
  /** The GitHub login of `gh`, `null` when it is not signed in. */
  readonly gh: string | null;
}

export type HostKeyType = 'ED25519' | 'ECDSA' | 'RSA';

/** Why something does not work, and what to do about it. */
export interface Problem {
  readonly code: string;
  readonly message: string;
  readonly fix?: string;
  /** With `host_key_changed`: the fingerprint the server shows now, `SHA256:…`. */
  readonly seen?: string;
  /** With `seen`: what `ssh` calls a key of that kind. An older relay does not say. */
  readonly keyType?: HostKeyType;
  /**
   * With `host_key_changed`: nobody has said yes to a key of this server before, so none changed.
   * It has no code of its own, as a page from before has its question for that code alone: of any
   * other it makes a wrong password, and there nobody gets on.
   */
  readonly isFirst?: boolean;
}

export type StepId = 'connect' | 'system' | 'memory' | 'lol' | 'providers' | 'github' | 'workspace';
export type StepState = 'todo' | 'doing' | 'done' | 'skipped' | 'failed';

export interface Step {
  readonly id: StepId;
  readonly state: StepState;
  readonly detail?: string;
}

export type AlertKind = 'disk' | 'memory' | 'load' | 'oom';

export interface Alert {
  readonly kind: AlertKind;
  readonly level: 'warn' | 'bad';
  /**
   * Percent for disk and memory, load per core for load, the killed program for oom: `bad` when the
   * server was out of memory, `warn` when that program was at a ceiling of its own. Empty when the
   * kernel's words cannot be read: then nobody knows which program it was, or why.
   */
  readonly value: number | string;
  readonly at: Millis;
}

/** Something that can go because it is made again by itself. */
export interface Reclaim {
  readonly id: string;
  readonly bytes: number;
}

export interface Care {
  readonly alerts: readonly Alert[];
  /** Unset until somebody asked, or the disk was over its limit. */
  readonly reclaim?: readonly Reclaim[];
  readonly lastClean?: { readonly at: Millis; readonly freed: number; readonly auto: boolean };
}

/**
 * `online`: all its sessions were told before this was, and `session.gone` for those that ended
 * meanwhile. Until then the list may lack some. An older relay says it as soon as it is connected.
 */
export type BoxState = 'connecting' | 'setup' | 'online' | 'offline' | 'refused';

export interface Box {
  readonly id: string;
  readonly name: string;
  readonly host: string;
  readonly port: number;
  readonly user: string;
  readonly state: BoxState;
  /** Set while `state` is offline or refused. */
  readonly why?: Problem;
  /** Place in the list. */
  readonly order: number;
  /** How many lols work here at once; more wait in the queue. */
  readonly limit: number;
  /** Where tasks and terminals were started from here, the latest first, at most eight. */
  readonly recent?: readonly Pick<Dir, 'path' | 'name'>[];
  readonly facts?: Facts;
  /**
   * Where it stands, as it hears that itself: two letters A-Z (ISO 3166-1). Not told by a relay of
   * before 1.18, nor for a server that could not find out.
   */
  readonly country?: string;
  readonly vitals?: Vitals;
  readonly setup: readonly Step[];
  readonly care: Care;
  /**
   * The member's new SSH key has not signed in here yet, and the relay keeps the one before it for
   * this server: until then, and while it is connected for as long as that takes.
   */
  readonly oldKeyUntil?: Millis;
}

export interface Dir {
  /** Absolute. */
  readonly path: string;
  /** `org/repo` when it lies at `~/workspace/<org>/<repo>` (`org/repo/src`), else the path from home. */
  readonly name: string;
  readonly branch: string | null;
  readonly usedAt: Millis;
}

export interface FileEntry {
  readonly name: string;
  /** Of a link: what it leads to. */
  readonly kind: 'dir' | 'file';
  readonly size: number;
}

export interface FileList {
  /** Absolute. */
  readonly dir: string;
  /** Folders first, each by name. */
  readonly entries: readonly FileEntry[];
  /** There are more than are told. */
  readonly more: boolean;
}

/** A path that a program printed, as it is on the server. */
export interface FoundPath {
  /** Absolute, without `.` and `..`. */
  readonly path: string;
  /** Of a link: what it leads to. */
  readonly kind: 'dir' | 'file';
  /** Where to look at it from: of a file the repository it is in, else its folder; a folder itself. */
  readonly root: string;
}

export interface FileNames {
  /** From the folder that was asked for: `src/a.ts`. */
  readonly names: readonly string[];
  /** There are more than are told. */
  readonly more: boolean;
}

/** Which part of a text it is, where it is not all of it: bytes, counted from 0, up to `to`. */
export interface TextPart {
  /** The number of its first line, from 1. */
  readonly line: number;
  readonly from: number;
  readonly to: number;
  /** Of the whole file. */
  readonly size: number;
}

/** One that a page has, and the stamp it came with. */
export interface SeenPart extends Omit<TextPart, 'size'> {
  readonly stamp: string;
}

export interface TextWanted {
  readonly box: string;
  readonly path: string;
  /** Of a text that is too large to go at once: a line, or the end. */
  readonly near?: number | 'end';
  /** Lines are counted from there on while it is as it was, and not from the start of the file. */
  readonly seen?: SeenPart;
}

/** A part of a file as it is. */
export interface FilePart {
  /** In base64; fewer than were asked for at the end of the file. */
  readonly bytes: string;
  /** Of the whole file. */
  readonly size: number;
  /** Another one when the file is another. */
  readonly stamp: string;
  /**
   * Where it really is, when a link leads there: what a program keeps beside it is there too. Only
   * with a part that was asked for without a stamp; an older relay never says it.
   */
  readonly path?: string;
}

export interface ChangedFiles {
  readonly files: readonly ChangedFile[];
  /** There are more than this shows. */
  readonly more: boolean;
  /** Where the repository stands. Unset outside of one, and by an older relay. */
  readonly repo?: Repo;
}

/** The repository a folder is in. */
export interface Repo {
  /** Absolute. */
  readonly root: string;
  /** `null` when a commit is checked out and no branch. */
  readonly branch: string | null;
  /** The last commit, shortened; `null` before the first one. */
  readonly commit: string | null;
  /** What it is compared with: `origin/main`. `null`: this branch is nowhere but here. */
  readonly upstream: string | null;
  /** Commits that are only here, and only there; 0 without `upstream`. */
  readonly ahead: number;
  readonly behind: number;
}

/** What git sees changed since the last commit, or not in it yet. */
export interface ChangedFile {
  /** Absolute. */
  readonly path: string;
  /** From the root of the repo. */
  readonly name: string;
  readonly state: 'new' | 'changed' | 'gone';
  /** Two branches do not agree on it, and nobody has settled that yet. */
  readonly isConflict?: true;
  /** The name it had in the last commit, from the root of the repo, when it has another one now. */
  readonly was?: string;
  /** Lines since the last commit. Unset where nobody counted: no text, too much of it. */
  readonly added?: number;
  readonly removed?: number;
  /**
   * A third text of it is staged: neither the one in the folder nor the last commit's. For a page of
   * before 1.18, which has a button that loses it.
   */
  readonly isStagedApart?: boolean;
  /** When it was last written, so that a page sees that it was written again. Unset when it is gone. */
  readonly at?: Millis;
}

/** A line of a file that has what somebody looks for. */
export interface FoundLine {
  /** The file, from the folder that was asked for: `src/a.ts`. */
  readonly name: string;
  /** From 1. */
  readonly line: number;
  /** Cut around the first find where it is long. */
  readonly text: string;
  /** Where in `text`: from, to, as a string counts. Empty when the server's own tool does not say. */
  readonly at: readonly (readonly [from: number, to: number])[];
}

export interface FoundLines {
  /** By file, in the order of their names; in a file by line. */
  readonly lines: readonly FoundLine[];
  /** There are more than are told. */
  readonly more: boolean;
}

export type SessionKind = 'lol' | 'shell';

export type SessionState =
  /** Waits for a free place on its box. */
  | 'queued'
  | 'starting'
  /** Waits for the next line. Also a shell. */
  | 'idle'
  | 'working'
  /** Its questions wait for an answer. */
  | 'asking'
  | 'paused'
  /** Out of fuel, or the provider is down: goes on by itself. */
  | 'parked'
  | 'done'
  /** Only a person can go on: a payment, a refused key. */
  | 'blocked'
  | 'stopped'
  /** Its process is gone. */
  | 'ended';

export interface Pr {
  readonly number: number;
  /** `owner/repo` when it is not the session's own. */
  readonly repo?: string;
  readonly title?: string;
  readonly url?: string;
  readonly state: string;
  /** All of its checks together, where somebody asked. */
  readonly checks?: 'passed' | 'failed' | 'running';
}

export interface Question {
  readonly q: string;
  /** The recommended one first. */
  readonly options: readonly string[];
  readonly why?: string;
}

export interface Ask {
  readonly questions: readonly Question[];
  /** The first options are taken then; `null`: it waits for the answer. */
  readonly until: Millis | null;
}

export interface Session {
  readonly id: string;
  readonly box: string;
  readonly kind: SessionKind;
  /** Of a shell opened beside a lol: that session. */
  readonly beside: string | null;
  /** A tmux session that was not started from here: whoever closes it is asked. */
  readonly external: boolean;
  /** Of a shell: where it is now. */
  readonly dir: string;
  /** As `Dir.name`. */
  readonly name: string;
  /** Of a shell: the program in front, `htop`; `null` at its prompt. Unset where nobody can tell. */
  readonly runs?: string | null;
  /** Of a shell `idle`, or what the lol says that somebody runs in it by hand. */
  readonly state: SessionState;
  readonly reason?: string;
  /** What it was asked to do, as typed. */
  readonly goal: string | null;
  /** 0–100; `null` when nobody can say. */
  readonly percent: number | null;
  readonly eta: { readonly seconds: number; readonly range: number | null } | null;
  readonly startedAt: Millis;
  readonly changedAt: Millis;
  readonly todo: { readonly done: number; readonly total: number };
  readonly prs: readonly Pr[];
  readonly tokens: number;
  readonly costUsd: number | null;
  readonly costEstimated: boolean;
  readonly model: string | null;
  readonly ask: Ask | null;
  /** The run ended or asks, and this member has not opened it since. */
  readonly unseen: boolean;
}

/** Which host OpenRouter picks: decision 031. */
export type Sort = 'price' | 'throughput' | 'latency' | 'balanced';

export interface Provider {
  /** As in lol's config: `openrouter`, `work.router`. */
  readonly name: string;
  readonly url: string;
  /** The last four characters of the key, `null` when it has none. */
  readonly key: string | null;
  /** Only where the URL is OpenRouter's. */
  readonly sort: Sort | null;
  readonly models: number | null;
  readonly why?: Problem;
  readonly addedAt: Millis;
}

export interface SshKey {
  readonly publicKey: string;
  readonly fingerprint: string;
  /** Made by the relay, or brought by the member. */
  readonly source: 'made' | 'brought';
}

export interface Defaults {
  /** A model ref for new sessions; `null`: lol's own default. */
  readonly model: string | null;
}
