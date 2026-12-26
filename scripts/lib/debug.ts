// The debug build of one program, and becoming it: bin/dev and bin/mem.

import { dlopen } from 'bun:ffi';
import { existsSync } from 'node:fs';
import { constants } from 'node:os';
import { join } from 'node:path';
import { build, buildDir, configure, holderNote, lockBuild, provenCxx, useSeat } from './cmake';
import { run } from './exec';
import { Steps } from './log';
import { needCxx, needTools, needVcpkg } from './toolchain';

/** The environment this was started with: the build adds to it, the program must not see that. */
const GIVEN = { ...process.env };

/** Builds `target` in the debug preset, and nothing else; its path. */
export async function buildDebug(script: string, target: 'lol' | 'lol_tests'): Promise<string> {
  const root = join(import.meta.dir, '../..');
  const steps = new Steps({ script: `${script}${useSeat(script)}`, root, run });
  needTools(script, ['cmake', 'ninja']);
  needVcpkg(script);
  const binary = join(buildDir(root, 'debug'), target);
  // A first build fills the machine and waits for its turn; the few files of a later one do not.
  const first = !existsSync(binary);
  using lock = await lockBuild(steps, root, 'debug', script);
  steps.locks.push(lock);
  const cxx = await needCxx(run, script, process.env, provenCxx(root, 'debug'));
  await configure(steps, root, 'debug', cxx); // this one may queue: only then does the note change
  if (!first) lock.note(holderNote(script, false));
  await build(steps, root, 'debug', [target], { heavy: first });
  return binary;
}

/**
 * Replaces this process with a program, as a shell's `exec` does: the terminal, a signal and the
 * exit code are the program's own, and nothing of the script stays in memory. Bun ignores two
 * signals, and what is ignored stays so in the next program: `lol | head` would never end.
 */
export function become(program: string, args: readonly string[]): never {
  const libc = dlopen(process.platform === 'darwin' ? 'libSystem.B.dylib' : 'libc.so.6', {
    signal: { args: ['i32', 'ptr'], returns: 'ptr' },
  });
  const SIG_DFL = null;
  for (const n of [constants.signals.SIGPIPE, constants.signals.SIGXFSZ])
    libc.symbols.signal(n, SIG_DFL);
  if (process.execve === undefined) throw new Error('this Bun has no process.execve: bun upgrade');
  return process.execve(program, [program, ...args], GIVEN);
}
