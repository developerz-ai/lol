// flock(2) held by an object: released by its disposer, and by the kernel when its process dies (and
// every process it passed the descriptor to), so a kill -9 never leaves a stale lock, as a pid file
// would. Bun has no flock of its own.

import { dlopen } from 'bun:ffi';
import {
  closeSync,
  constants,
  fstatSync,
  ftruncateSync,
  mkdirSync,
  openSync,
  readFileSync,
  type Stats,
  statSync,
  writeSync,
} from 'node:fs';
import { dirname } from 'node:path';

const LOCK_EX = 2;
const LOCK_NB = 4;
const LOCK_UN = 8;

const libc = dlopen(process.platform === 'darwin' ? 'libSystem.B.dylib' : 'libc.so.6', {
  flock: { args: ['i32', 'i32'], returns: 'i32' },
});

export interface Lock extends Disposable {
  readonly path: string;
  /** For a child that must keep the lock when this process is killed (RunOptions.fds). */
  readonly fd: number;
  /** Replaces what the lock file says of its holder; nothing for a directory. */
  note(text: string): void;
}

const statOf = (path: string): Stats | undefined => statSync(path, { throwIfNoEntry: false });

/**
 * The exclusive lock on `path` (a directory, or a file created when missing), or undefined when
 * someone holds it or it was deleted meanwhile. `note` is written into a lock file for whoever
 * waits (holderOf); a directory carries none.
 */
export function tryLock(path: string, note = ''): Lock | undefined {
  const dir = statOf(path)?.isDirectory() === true;
  if (!dir) mkdirSync(dirname(path), { recursive: true });
  let fd: number;
  try {
    fd = openSync(path, dir ? constants.O_RDONLY : constants.O_RDWR | constants.O_CREAT, 0o644);
  } catch (error) {
    // Gone since the line above: bin/doctor renames a build dir away before it empties it.
    if ((error as NodeJS.ErrnoException).code === 'ENOENT') return undefined;
    throw error;
  }
  const mine = libc.symbols.flock(fd, LOCK_EX | LOCK_NB) === 0;
  // Locked, but the name may lead to another file by now (its last holder deleted it).
  const same = mine && statOf(path)?.ino === fstatSync(fd).ino;
  if (!same) {
    closeSync(fd);
    return undefined;
  }
  const write = (text: string): void => {
    if (dir) return;
    ftruncateSync(fd, 0);
    writeSync(fd, text, 0);
  };
  write(note);
  let open = true;
  return {
    path,
    fd,
    note: write,
    [Symbol.dispose]: () => {
      if (!open) return;
      open = false;
      // Unlocked, not only closed: a process it was passed to may live on with a copy.
      libc.symbols.flock(fd, LOCK_UN);
      closeSync(fd);
    },
  };
}

/** What the lock file's holder (or its last one) wrote; '' when there is none. */
export function holderOf(path: string): string {
  try {
    return readFileSync(path, 'utf8');
  } catch {
    return '';
  }
}
