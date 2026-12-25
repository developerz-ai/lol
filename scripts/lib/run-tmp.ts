// The TMPDIR of a test run: one directory per run, on tmpfs when the box has a usable one. The
// tests create and fsync thousands of files, and one `syncfs` waits for every other test's dirty
// pages: on a disk that is most of their time (the ten slowest: 137 s summed, 88 s on tmpfs). Its
// owner removes it with everything in it, red or green; what a kill -9 left, the next run sweeps.

import {
  existsSync,
  lstatSync,
  mkdirSync,
  readdirSync,
  rmSync,
  statfsSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { Runner } from './exec';
import { refuse, ScriptExit } from './exit';
import { type Lock, tryLock } from './lock';

/** The tmpfs every Linux has; a container's may be 64 MiB, a hardened box's mounted noexec. */
export const TMPFS = '/dev/shm';

/** Free space the tmpfs must have, in MiB: the fast tests, 8 at a time, held 600 at their peak. */
export const NEED_MIB = 2048;

/** The lock file beside a run's directory: what says the directory is ours to remove. */
const LOCK_FILE = /^([0-9a-f]{8})\.lock$/;

export interface RunTmp extends Disposable {
  readonly path: string;
  /** Held while the run, or a test process it was passed to, is alive: no sweep takes `path`. */
  readonly lock: Lock;
  /** For the summary line: where it is and, when that is a disk, why. */
  readonly where: string;
}

export interface RunTmpOptions {
  readonly tmpfs?: string;
  /** The system temp dir: never inside this checkout, whose .git every "no repository here" test
   * would then find. */
  readonly disk?: string;
  readonly needMib?: number;
  /** Where a directory that could not be removed is named (stderr). */
  readonly say?: Say;
}

/** Removes a tree whatever its modes: a test killed half-way leaves unlistable directories. */
export function removeTree(path: string): void {
  const options = { recursive: true, force: true, maxRetries: 3, retryDelay: 100 } as const;
  try {
    rmSync(path, options);
  } catch {
    Bun.spawnSync(['chmod', '-R', 'u+rwX', path]);
    rmSync(path, options);
  }
}

type Say = (text: string) => void;

/** Removes a run's directory and then its lock file; one that stays is named, and swept again. */
function removeRun(path: string, lock: Lock, say: Say): void {
  using _held = lock;
  try {
    removeTree(path);
    rmSync(lock.path);
  } catch (error) {
    say(`cannot remove ${path}: ${error instanceof Error ? error.message : String(error)}`);
  }
}

/**
 * The directory in `base` that holds the runs, made when missing: this user's alone (0700), so
 * nothing in it is anyone else's. A link, or one others can write in, is refused, never swept.
 */
function runsDir(base: string): string {
  const uid = process.getuid?.();
  const path = join(base, `lol-runs-${uid}`);
  try {
    mkdirSync(path, { mode: 0o700 });
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code !== 'EEXIST') throw error;
  }
  const stat = lstatSync(path);
  if (!stat.isDirectory() || stat.uid !== uid || (stat.mode & 0o077) !== 0)
    throw refuse(`${path} is not a directory of yours alone (0700): remove it, or set TMPDIR`);
  return path;
}

/** Removes the runs in `runs` that are dead: a lock file nobody holds. Nothing else is touched. */
function sweep(runs: string, say: Say): void {
  for (const name of readdirSync(runs)) {
    const id = LOCK_FILE.exec(name)?.[1];
    if (id === undefined) continue;
    const dead = tryLock(join(runs, name));
    if (dead !== undefined) removeRun(join(runs, id), dead, say);
  }
}

/** A new locked directory in `base`, once the dead ones are gone. */
function create(base: string, say: Say): { path: string; lock: Lock } {
  const runs = runsDir(base);
  sweep(runs, say);
  for (let left = 10; left > 0; left -= 1) {
    const path = join(runs, crypto.randomUUID().slice(0, 8));
    // The lock first: a directory is never there without one. Another run's sweep may take it.
    const lock = tryLock(`${path}.lock`);
    if (lock === undefined) continue;
    try {
      mkdirSync(path, { mode: 0o700 });
      return { path, lock };
    } catch (error) {
      rmSync(lock.path); // or a sweep would take what is at `path` for a dead run's
      lock[Symbol.dispose]();
      throw error;
    }
  }
  throw new Error(`cannot lock a directory in ${runs}`);
}

/** Why a test run cannot live in `dir`'s filesystem, or undefined: the tests run fake programs
 * they wrote there. */
async function unfit(run: Runner, dir: string, needMib: number): Promise<string | undefined> {
  const fs = statfsSync(dir);
  const free = Math.floor((fs.bavail * fs.bsize) / 2 ** 20);
  if (free < needMib) return `${free} MiB free, ${needMib} needed`;
  const probe = join(dir, 'probe');
  writeFileSync(probe, '#!/bin/sh\nexit 0\n', { mode: 0o700 });
  const started = await run([probe]).catch(() => undefined);
  rmSync(probe);
  return started?.code === 0 ? undefined : 'mounted noexec';
}

/** The run's TMPDIR: on tmpfs when it is writable, large enough and runs programs, else on disk. */
export async function runTmp(run: Runner, options: RunTmpOptions = {}): Promise<RunTmp> {
  const { tmpfs = TMPFS, disk = tmpdir(), needMib = NEED_MIB } = options;
  const say: Say = options.say ?? ((text) => process.stderr.write(`${text}\n`));
  const own = ({ path, lock }: { path: string; lock: Lock }, where: string): RunTmp => ({
    path,
    lock,
    where,
    [Symbol.dispose]: () => removeRun(path, lock, say),
  });
  let why = 'not there';
  if (existsSync(tmpfs)) {
    let made: { path: string; lock: Lock } | undefined;
    try {
      made = create(tmpfs, say);
    } catch (error) {
      why =
        error instanceof ScriptExit
          ? error.message
          : `not writable (${(error as NodeJS.ErrnoException).code ?? String(error)})`;
    }
    if (made !== undefined) {
      const reason = await unfit(run, made.path, needMib).catch((error: unknown) => String(error));
      const tmp = own(made, `TMPDIR on ${tmpfs}`);
      if (reason === undefined) return tmp;
      tmp[Symbol.dispose]();
      why = reason;
    }
  }
  return own(create(disk, say), `TMPDIR on disk, ${disk} (${tmpfs}: ${why})`);
}
