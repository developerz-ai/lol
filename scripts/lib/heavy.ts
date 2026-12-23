// The machine-wide queue for heavy work (builds, test suites, gates) on a shared box. `heavy` is
// the box's tool, not lol's: on PATH it queues the command; nested inside a held slot, in CI, or
// absent, the command runs as is.

import { closeSync, openSync, readFileSync } from 'node:fs';
import { EXIT, red, refuse, ScriptExit, shutdown } from './exit';

export type Env = Readonly<Record<string, string | undefined>>;

/** Set by `heavy` for what runs inside a slot: a nested call does not queue again. */
const HOLD = 'ULTIMATE_HEAVY_HOLD';

/** argv, queued through `heavy` when this box has it and we are not already inside a slot. */
export function heavyWrap(
  argv: readonly string[],
  env: Env = process.env,
  which: (tool: string) => string | null = (tool) => Bun.which(tool),
): readonly string[] {
  if (inSlot(env)) return argv;
  if (which('heavy') === null) return argv;
  return ['heavy', ...argv];
}

/** Inside a slot already, or on a CI runner, the job's own box: nothing queues. */
export const inSlot = (env: Env): boolean =>
  env['GITHUB_ACTIONS'] !== undefined || env[HOLD] !== undefined;

/** Who a waiting run waits for, from the line heavy says; undefined when it does not name them. */
export const holders = (log: string): string | undefined =>
  /(?:held by|running:) (.+?)(?: — |$)/m.exec(log)?.[1];

/** How many times a waiting run looks whether heavy has said why, before it says so without. */
const MAX_LOOKS = 10;

export interface SlotOptions {
  /** What the queue shows. */
  readonly label: string;
  /** Gains the slot's variable while it is held, so every step inside runs as is. */
  readonly env: Record<string, string | undefined>;
  /** heavy's own lines (what it waits for) go here. */
  readonly logFile: string;
  /** Told once, when the slot is not there at once. */
  readonly say: (text: string) => void;
  readonly signal?: AbortSignal;
  readonly which?: (tool: string) => string | null;
  /** The queue's program; a test's fake. */
  readonly heavy?: string;
  readonly sayAfterMs?: number;
}

export interface Slot extends Disposable {
  readonly waitedMs: number;
}

/**
 * One slot for a whole run, or undefined when there is nothing to queue for (heavyWrap). A run
 * whose every step queues by itself goes to the end of the line each time: on a busy box a build
 * and its tests waited twice, and the summary's step times were mostly the wait. The slot is a
 * `heavy` child that lives until its stdin closes, so it ends with this process however it dies.
 */
export async function takeSlot(o: SlotOptions): Promise<Slot | undefined> {
  if (heavyWrap(['x'], o.env, o.which).length === 1) return undefined;
  const signal = o.signal ?? shutdown.signal;
  const started = performance.now();
  const hold = `printf '%s\\n' "$${HOLD}"; exec cat > /dev/null`;
  const log = openSync(o.logFile, 'w');
  const holder = Bun.spawn([o.heavy ?? 'heavy', '--label', o.label, 'sh', '-c', hold], {
    stdin: 'pipe',
    stdout: 'pipe',
    stderr: log,
  });
  closeSync(log);
  const stop = (): void => holder.kill('SIGTERM');
  if (signal.aborted) stop();
  signal.addEventListener('abort', stop);
  // heavy itself takes seconds to start on a full box: its line, which names them, is waited for.
  const every = o.sayAfterMs ?? 3000;
  let looks = 0;
  const tell = (): void => {
    const log = readFileSync(o.logFile, 'utf8');
    looks += 1;
    if (log === '' && looks < MAX_LOOKS) {
      slow = setTimeout(tell, every);
      return;
    }
    const who = holders(log);
    o.say(
      who === undefined
        ? `waiting for a heavy slot (${o.logFile} says for whom)`
        : `waiting for a heavy slot, held by ${who}`,
    );
  };
  let slow = setTimeout(tell, every);
  let said = '';
  try {
    const reader = holder.stdout.getReader();
    const text = new TextDecoder();
    while (!said.includes('\n')) {
      const { done, value } = await reader.read();
      if (done) break;
      said += text.decode(value, { stream: true });
    }
    reader.releaseLock();
  } finally {
    clearTimeout(slow);
    signal.removeEventListener('abort', stop);
  }
  if (signal.aborted) throw new ScriptExit(130, '');
  if (!said.includes('\n')) {
    const code = await holder.exited;
    const why = readFileSync(o.logFile, 'utf8').trim().split('\n').at(-1) ?? '';
    throw (code === EXIT.refused ? refuse : red)(`heavy gave no slot (exit ${code}): ${why}`);
  }
  o.env[HOLD] = said.trimEnd();
  let held = true;
  return {
    waitedMs: Math.round(performance.now() - started),
    [Symbol.dispose]: () => {
      if (!held) return;
      held = false;
      delete o.env[HOLD];
      void holder.stdin.end();
    },
  };
}
