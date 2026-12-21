// The TMPDIR of a test run: one directory per run, on tmpfs when the box has a usable one. The
// tests create and fsync thousands of files, and one `syncfs` waits for every other test's dirty
// pages: on a disk that is most of their time (the ten slowest: 137 s summed, 88 s on tmpfs). Its
// owner removes it with everything in it, red or green; what a kill -9 left, the next run sweeps.

import {
  existsSync,
  lstatSync,
  mkdtempSync,
  readdirSync,
  rmSync,
  statfsSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { Runner } from './exec';
import { type Lock, tryLock } from './lock';

/** The tmpfs every Linux has; a container's may be 64 MiB, a hardened box's mounted noexec. */
export const TMPFS = '/dev/shm';

/** Free space the tmpfs must have, in MiB: the fast tests, 8 at a time, held 600 at their peak. */
export const NEED_MIB = 2048;

const PREFIX = 'lol-run-';

export interface RunTmp extends Disposable {
  readonly path: string;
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
  readonly say?: (text: string) => void;
}

/** Removes a tree whatever its modes: a test killed half-way leaves unlistable directories. */
function removeTree(path: string): void {
  const options = { recursive: true, force: true, maxRetries: 3, retryDelay: 100 } as const;
  try {
    rmSync(path, options);
  } catch {
    Bun.spawnSync(['chmod', '-R', 'u+rwX', path]);
    rmSync(path, options);
  }
}

/** Removes the run directories in `base` whose run is dead: nobody holds their lock. */
function sweep(base: string): void {
  for (const name of readdirSync(base)) {
    if (!name.startsWith(PREFIX)) continue;
    const path = join(base, name);
    const stat = lstatSync(path, { throwIfNoEntry: false });
    if (stat?.isDirectory() !== true || stat.uid !== process.getuid?.()) continue;
    using dead = tryLock(path);
    if (dead !== undefined) removeTree(path);
  }
}

/** A new locked directory in `base`; another run's sweep may take one before its lock is on. */
function create(base: string): { path: string; lock: Lock } {
  for (let left = 10; left > 0; left -= 1) {
    const path = mkdtempSync(join(base, PREFIX));
    const lock = tryLock(path);
    if (lock !== undefined) return { path, lock };
    rmSync(path, { recursive: true, force: true });
  }
  throw new Error(`cannot lock a directory in ${base}`);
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
  const say = options.say ?? ((text) => process.stderr.write(`${text}\n`));
  const own = ({ path, lock }: { path: string; lock: Lock }, where: string): RunTmp => ({
    path,
    where,
    [Symbol.dispose]: () => {
      try {
        removeTree(path);
      } catch (error) {
        say(`cannot remove ${path}: ${error instanceof Error ? error.message : String(error)}`);
      }
      lock[Symbol.dispose]();
    },
  });
  let why = 'not there';
  if (existsSync(tmpfs)) {
    let made: { path: string; lock: Lock } | undefined;
    try {
      sweep(tmpfs);
      made = create(tmpfs);
    } catch (error) {
      why = `not writable (${(error as NodeJS.ErrnoException).code ?? String(error)})`;
    }
    if (made !== undefined) {
      const reason = await unfit(run, made.path, needMib).catch((error: unknown) => String(error));
      const tmp = own(made, `TMPDIR on ${tmpfs}`);
      if (reason === undefined) return tmp;
      tmp[Symbol.dispose]();
      why = reason;
    }
  }
  sweep(disk);
  return own(create(disk), `TMPDIR on disk, ${disk} (${tmpfs}: ${why})`);
}
