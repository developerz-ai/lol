// Which server and which folder a new task gets, before anybody chooses.
import type { Box, Dir, Session, Vitals } from '@web/protocol';
import { share } from '../parts/format';
import { takesPlace } from '../parts/state';

export interface BoxLoad {
  readonly box: Box;
  /** Tasks that hold a place, and those that wait for one. */
  readonly tasks: number;
  readonly queued: number;
  /** A task that starts now gets a place at once. */
  readonly hasPlace: boolean;
  /** Percent; `null` while nobody measured. */
  readonly cpu: number | null;
  readonly mem: number | null;
}

export const loadOf = (
  box: Box,
  sessions: readonly Session[],
  vitals: Vitals | undefined,
): BoxLoad => {
  const here = sessions.filter((session) => session.box === box.id);
  const tasks = here.filter(takesPlace).length;
  const queued = here.filter((session) => session.state === 'queued').length;
  return {
    box,
    tasks,
    queued,
    hasPlace: queued === 0 && tasks < box.limit,
    cpu: vitals === undefined ? null : Math.round(vitals.cpu),
    mem: vitals === undefined ? null : share(vitals.mem),
  };
};

const strain = (load: BoxLoad): number => (load.cpu ?? 50) + (load.mem ?? 50);

/** The freest first: one with a place, then fewer tasks, then less CPU and memory in use. */
export const byFreedom = (loads: readonly BoxLoad[]): readonly BoxLoad[] =>
  loads.toSorted(
    (a, b) =>
      Number(b.hasPlace) - Number(a.hasPlace) ||
      a.tasks + a.queued - (b.tasks + b.queued) ||
      strain(a) - strain(b),
  );

export type Target =
  | { readonly is: 'dir'; readonly dir: Dir }
  /** `org/repo`, not there yet. */
  | { readonly is: 'clone'; readonly repo: string };

export const nameOf = (target: Target): string =>
  target.is === 'dir' ? target.dir.name : target.repo;

const REPO = /^[\w][\w.-]*\/[\w.][\w.-]*$/;

/** `org/repo`, also out of an address somebody pasted; nothing for anything else. */
export const repoOf = (text: string): string | undefined => {
  const name = text
    .trim()
    .replace(/^(https?:\/\/|ssh:\/\/)?(git@)?github\.com[/:]/i, '')
    .replace(/^\/+|(\.git)?\/*$/g, '');
  return REPO.test(name) ? name : undefined;
};

/** Folders that hold every word, those that begin with it first; what is left is by last use. */
export const findDirs = (dirs: readonly Dir[], query: string): readonly Dir[] => {
  const words = (repoOf(query) ?? query).toLowerCase().split(/\s+/).filter(Boolean);
  const [first = ''] = words;
  const rank = (dir: Dir): number => {
    const name = dir.name.toLowerCase();
    return name.startsWith(first) || name.slice(name.lastIndexOf('/') + 1).startsWith(first)
      ? 0
      : 1;
  };
  return dirs
    .filter((dir) => words.every((word) => dir.name.toLowerCase().includes(word)))
    .toSorted((a, b) => rank(a) - rank(b) || b.usedAt - a.usedAt);
};

/** What `query` could clone: a repository that is not among the folders. */
export const cloneable = (dirs: readonly Dir[], query: string): string | undefined => {
  const repo = repoOf(query);
  if (repo === undefined) return undefined;
  const there = dirs.some((dir) => dir.name.toLowerCase() === repo.toLowerCase());
  return there ? undefined : repo;
};

/**
 * The folder to begin with: the one asked for, else the one of last time, cloned where it is not,
 * else the one used last.
 */
export const firstTarget = (
  dirs: readonly Dir[],
  asked: string | undefined,
  last: string | undefined,
): Target | undefined => {
  const dir = dirs.find((each) => each.path === asked) ?? dirs.find((each) => each.name === last);
  if (dir !== undefined) return { is: 'dir', dir };
  const repo = last === undefined ? undefined : cloneable(dirs, last);
  if (repo !== undefined) return { is: 'clone', repo };
  const [newest] = findDirs(dirs, '');
  return newest === undefined ? undefined : { is: 'dir', dir: newest };
};

/** What was chosen last time. */
export interface Last {
  readonly box?: string | undefined;
  /** `Dir.name`: the same folder on another server. */
  readonly folder?: string | undefined;
  /** Unset: lol's own. */
  readonly model?: string | undefined;
}

const KEY = 'lol.start';

export const readLast = (store: () => Pick<Storage, 'getItem'>): Last => {
  try {
    const kept: unknown = JSON.parse(store().getItem(KEY) ?? '{}');
    const word = (name: string): string | undefined => {
      const value = (kept as Record<string, unknown> | null)?.[name];
      return typeof value === 'string' ? value : undefined;
    };
    return { box: word('box'), folder: word('folder'), model: word('model') };
  } catch {
    // Switched off or cut short: as the first time.
    return {};
  }
};

export const writeLast = (store: () => Pick<Storage, 'setItem'>, last: Last): void => {
  try {
    store().setItem(KEY, JSON.stringify(last));
  } catch {
    // The next task is chosen anew.
  }
};
