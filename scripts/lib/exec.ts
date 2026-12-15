// Child processes. Every command a script runs starts here, so streaming, logs and timeouts work
// the same everywhere, and tests swap the Runner for a fake.

import { appendFileSync, mkdirSync, writeFileSync } from 'node:fs';
import { dirname } from 'node:path';

export interface RunOptions {
  readonly cwd?: string;
  /** Added to (or, with a value of undefined, removed from) the inherited environment. */
  readonly env?: Readonly<Record<string, string | undefined>>;
  readonly input?: string;
  /** Killed (SIGTERM, then SIGKILL 5 s later) past this; the result has timedOut and code 124. */
  readonly timeoutMs?: number;
  /** stdout and stderr, interleaved as they arrive, are written here instead of kept in memory. */
  readonly logFile?: string;
  /** With logFile: also stream the output to this process's stderr (CI, LOL_VERBOSE). */
  readonly tee?: boolean;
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
): Promise<void> {
  for await (const chunk of stream) sink(chunk);
}

export const run: Runner = async (argv, options = {}) => {
  const started = performance.now();
  const [command] = argv;
  if (command === undefined) throw new Error('run: empty argv');
  if (
    Bun.which(command, { PATH: environment(options.env)['PATH'] ?? '' }) === null &&
    !command.includes('/')
  ) {
    return { code: 127, stdout: '', stderr: `${command}: not found\n`, timedOut: false, ms: 0 };
  }
  const proc = Bun.spawn([...argv], {
    cwd: options.cwd ?? process.cwd(),
    env: environment(options.env),
    stdin: options.input === undefined ? 'ignore' : new TextEncoder().encode(options.input),
    stdout: 'pipe',
    stderr: 'pipe',
  });
  let timedOut = false;
  let killer: ReturnType<typeof setTimeout> | undefined;
  const timer =
    options.timeoutMs === undefined
      ? undefined
      : setTimeout(() => {
          timedOut = true;
          proc.kill('SIGTERM');
          killer = setTimeout(() => proc.kill('SIGKILL'), 5000);
        }, options.timeoutMs);

  let stdout = '';
  let stderr = '';
  if (options.logFile !== undefined) {
    const file = options.logFile;
    mkdirSync(dirname(file), { recursive: true });
    writeFileSync(file, '');
    const sink = (chunk: Uint8Array): void => {
      appendFileSync(file, chunk);
      if (options.tee === true) process.stderr.write(chunk);
    };
    await Promise.all([pump(proc.stdout, sink), pump(proc.stderr, sink)]);
  } else {
    // One decoder per stream: a multi-byte character can straddle two chunks.
    const outDecoder = new TextDecoder();
    const errDecoder = new TextDecoder();
    const out: string[] = [];
    const err: string[] = [];
    await Promise.all([
      pump(proc.stdout, (c) => out.push(outDecoder.decode(c, { stream: true }))),
      pump(proc.stderr, (c) => err.push(errDecoder.decode(c, { stream: true }))),
    ]);
    stdout = out.join('') + outDecoder.decode();
    stderr = err.join('') + errDecoder.decode();
  }
  const exited = await proc.exited;
  if (timer !== undefined) clearTimeout(timer);
  if (killer !== undefined) clearTimeout(killer);
  return {
    code: timedOut ? 124 : exited,
    stdout,
    stderr,
    timedOut,
    ms: Math.round(performance.now() - started),
  };
};

/** True when the tool is on PATH. */
export const have = (tool: string): boolean => Bun.which(tool) !== null;
