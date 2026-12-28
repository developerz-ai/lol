// Child processes. Every command a script runs starts here, so streaming, logs, timeouts and
// cancellation work the same everywhere, and tests swap the Runner for a fake.

import { closeSync, mkdirSync, openSync, readdirSync, readFileSync, writeSync } from 'node:fs';
import { dirname } from 'node:path';
import { shutdown } from './exit';

export interface RunOptions {
  readonly cwd?: string;
  /** Added to (or, with a value of undefined, removed from) the inherited environment. */
  readonly env?: Readonly<Record<string, string | undefined>>;
  readonly input?: string;
  /** Descriptors of ours the command gets too, as 3, 4, …: a lock it must hold if we are killed. */
  readonly fds?: readonly number[];
  /**
   * The command's whole process group is killed (SIGTERM, then SIGKILL 5 s later) past this; the
   * result has timedOut and code 124.
   */
  readonly timeoutMs?: number;
  /** Aborting kills the process group the same way; the result has code 130. A SIGINT or
   * SIGTERM to the script (exit.ts shutdown) does the same for every running command. */
  readonly signal?: AbortSignal;
  /** Not stopped by the script's Ctrl-C/SIGTERM (exit.ts shutdown): for the cleanup that must run then. */
  readonly survivesShutdown?: boolean;
  /** stdout and stderr, interleaved as they arrive, are written here instead of kept in memory. */
  readonly logFile?: string;
  /** With logFile: each piece of the output as it is logged. */
  readonly onOutput?: (chunk: Uint8Array) => void;
}

export interface RunResult {
  readonly code: number;
  /** Empty when the output went to a logFile. */
  readonly stdout: string;
  readonly stderr: string;
  readonly timedOut: boolean;
  readonly ms: number;
}

export type Runner = (argv: readonly string[], options?: RunOptions) => Promise<RunResult>;

/** After the kill, a grandchild still holding the pipes is given this long before we stop reading. */
const DRAIN_MS = 10_000;

function environment(extra: RunOptions['env']): Record<string, string> {
  const env: Record<string, string> = {};
  for (const [key, value] of Object.entries(process.env)) if (value !== undefined) env[key] = value;
  for (const [key, value] of Object.entries(extra ?? {})) {
    if (value === undefined) delete env[key];
    else env[key] = value;
  }
  return env;
}

async function pump(
  stream: ReadableStream<Uint8Array>,
  sink: (chunk: Uint8Array) => void,
  stop: Promise<void>,
): Promise<void> {
  const reader = stream.getReader();
  // One listener per stream: cancelling the reader ends a pending read with done.
  void stop.then(() => reader.cancel().catch(() => undefined));
  try {
    for (;;) {
      const next = await reader.read();
      if (next.done) return;
      sink(next.value);
    }
  } finally {
    reader.releaseLock();
  }
}

/** Whether a line of /proc/<pid>/stat is of a process of this group that still runs. */
const runsIn = (stat: string, group: number): boolean => {
  // The name before them stands in brackets, and can hold blanks and brackets itself.
  const field = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
  // The state is that of the first thread, which can end before the others: so many are left.
  const [state = '', threads] = [field[0], Number(field[17])];
  return Number(field[2]) === group && (!['Z', 'X'].includes(state) || threads > 1);
};

/**
 * True while any process of the group is alive. A zombie is not: in a container whose first process
 * takes no orphans it stays for ever, and answers a signal.
 */
const groupAlive = (pid: number): boolean => {
  try {
    process.kill(-pid, 0);
  } catch {
    return false;
  }
  let all: readonly string[];
  try {
    all = readdirSync('/proc').filter((name) => /^\d+$/.test(name));
  } catch {
    return true; // a Mac, or a chroot without it: what answers may run
  }
  return (
    all.length === 0 ||
    all.some((name) => {
      try {
        return runsIn(readFileSync(`/proc/${name}/stat`, 'utf8'), pid);
      } catch {
        return false; // it has ended since
      }
    })
  );
};

export const run: Runner = async (argv, options = {}) => {
  const started = performance.now();
  const [command] = argv;
  if (command === undefined) throw new Error('run: empty argv');
  const env = environment(options.env);
  if (Bun.which(command, { PATH: env['PATH'] ?? '' }) === null && !command.includes('/')) {
    return { code: 127, stdout: '', stderr: `${command}: not found\n`, timedOut: false, ms: 0 };
  }
  const signals = [
    ...(options.survivesShutdown === true ? [] : [shutdown.signal]),
    ...(options.signal === undefined ? [] : [options.signal]),
  ];
  // Cancelled already: nothing is started, so nothing can touch a file.
  if (signals.some((sig) => sig.aborted))
    return { code: 130, stdout: '', stderr: 'cancelled before start\n', timedOut: false, ms: 0 };
  // The log opens before the spawn: a log that cannot be written never leaves a command running.
  let fd: number | undefined;
  if (options.logFile !== undefined) {
    mkdirSync(dirname(options.logFile), { recursive: true });
    fd = openSync(options.logFile, 'w');
  }
  const proc = Bun.spawn([...argv], {
    cwd: options.cwd ?? process.cwd(),
    env,
    stdio: [
      options.input === undefined ? 'ignore' : new TextEncoder().encode(options.input),
      'pipe',
      'pipe',
      ...(options.fds ?? []),
    ],
    // Its own process group, so a kill reaches the grandchildren that hold the pipes too.
    detached: true,
  });
  const group = (sig: NodeJS.Signals): void => {
    try {
      process.kill(-proc.pid, sig);
    } catch {
      proc.kill(sig); // the group is already gone
    }
  };
  let timedOut = false;
  let aborted = false;
  let killer: ReturnType<typeof setTimeout> | undefined;
  let release: () => void = () => undefined;
  const stopReading = new Promise<void>((resolve) => {
    release = resolve;
  });
  let drain: ReturnType<typeof setTimeout> | undefined;
  const kill = (): void => {
    if (killer !== undefined) return;
    group('SIGTERM');
    killer = setTimeout(() => group('SIGKILL'), 5000);
    drain = setTimeout(release, 5000 + DRAIN_MS);
  };
  const timer =
    options.timeoutMs === undefined
      ? undefined
      : setTimeout(() => {
          timedOut = true;
          kill();
        }, options.timeoutMs);
  const onAbort = (): void => {
    aborted = true;
    kill();
  };
  for (const signal of signals) {
    if (signal.aborted) onAbort();
    signal.addEventListener('abort', onAbort);
  }

  let stdout = '';
  let stderr = '';
  try {
    if (fd !== undefined) {
      const out = fd;
      const sink = (chunk: Uint8Array): void => {
        writeSync(out, chunk);
        options.onOutput?.(chunk);
      };
      await Promise.all([
        pump(proc.stdout, sink, stopReading),
        pump(proc.stderr, sink, stopReading),
      ]);
    } else {
      // One decoder per stream: a multi-byte character can straddle two chunks.
      const outDecoder = new TextDecoder();
      const errDecoder = new TextDecoder();
      const out: string[] = [];
      const err: string[] = [];
      await Promise.all([
        pump(proc.stdout, (c) => out.push(outDecoder.decode(c, { stream: true })), stopReading),
        pump(proc.stderr, (c) => err.push(errDecoder.decode(c, { stream: true })), stopReading),
      ]);
      stdout = out.join('') + outDecoder.decode();
      stderr = err.join('') + errDecoder.decode();
    }
    const exited = await proc.exited;
    return {
      code: timedOut ? 124 : aborted ? 130 : exited,
      stdout,
      stderr,
      timedOut,
      ms: Math.round(performance.now() - started),
    };
  } catch (error) {
    // A failed log write (a full disk): the command must not outlive its owner.
    kill();
    await proc.exited;
    throw error;
  } finally {
    for (const signal of signals) signal.removeEventListener('abort', onAbort);
    if (timer !== undefined) clearTimeout(timer);
    if (killer !== undefined) {
      // The leader is gone, but a descendant that ignores SIGTERM (and closed its pipes) may not
      // be: finish the teardown, the grace period and then SIGKILL, before letting go.
      const deadline = Date.now() + 5000;
      while (groupAlive(proc.pid) && Date.now() < deadline) await Bun.sleep(50);
      if (groupAlive(proc.pid)) group('SIGKILL');
      clearTimeout(killer);
    }
    if (drain !== undefined) clearTimeout(drain);
    if (fd !== undefined) closeSync(fd);
  }
};

/** True when the tool is on PATH. */
export const have = (tool: string): boolean => Bun.which(tool) !== null;
