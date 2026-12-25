// Exit codes shared by every bin/ script, and the one place a script's process ends.
//
//   0 pass · 1 red · 2 timed out (pr-wait) · 64 bad usage · 75 refused: a precondition is
//   missing, so nothing was graded · 79 the scoped gate passed and CI grades the rest
// 75 and 79 are not failures and never collapse into 1: an agent reads them to decide what next.

export const EXIT = {
  ok: 0,
  red: 1,
  timeout: 2,
  usage: 64,
  refused: 75,
  scoped: 79,
} as const;

export type ExitCode = (typeof EXIT)[keyof typeof EXIT];

/** Thrown to end a script with a code and a message for stderr. */
export class ScriptExit extends Error {
  constructor(
    readonly code: number,
    message: string,
  ) {
    super(message);
    this.name = 'ScriptExit';
  }
}

export const refuse = (message: string): ScriptExit => new ScriptExit(EXIT.refused, message);
export const usage = (message: string): ScriptExit => new ScriptExit(EXIT.usage, message);
export const red = (message: string): ScriptExit => new ScriptExit(EXIT.red, message);

/** What ends a script early: Ctrl-C, a kill, the terminal or the connection it runs in closed. */
const STOPS = ['SIGINT', 'SIGTERM', 'SIGHUP'] as const;

/**
 * Aborted by one of STOPS. Every command run() starts listens to it, so its whole process
 * group is killed, then the script's finally blocks clean up and main exits 130.
 */
export const shutdown = new AbortController();

/**
 * Ends `stream`; resolves when all that was written to it is read, or its reader is gone. Bun calls
 * back at once for an empty write and reports nothing pending, so only end() can be waited for.
 */
const drained = (stream: NodeJS.WriteStream): Promise<void> =>
  new Promise((resolve) => {
    stream.once('error', () => resolve());
    stream.end(() => resolve());
  });

/** How long a cancelled script still waits for a reader that may have stopped reading. */
const CANCELLED_DRAIN_MS = 500;

/** Resolves CANCELLED_DRAIN_MS after a Ctrl-C, one that came before the call included. */
const cancelled = (): Promise<void> =>
  new Promise((resolve) => {
    const soon = (): void => void setTimeout(resolve, CANCELLED_DRAIN_MS);
    if (shutdown.signal.aborted) soon();
    else shutdown.signal.addEventListener('abort', soon);
  });

/**
 * Run a script body and exit with its code. A ScriptExit prints its message; anything else is a
 * bug in the script: its stack goes to stderr and the exit is 1, never a silent 0.
 */
export async function main(body: () => Promise<number>): Promise<never> {
  const stop = (): void => shutdown.abort();
  for (const signal of STOPS) process.on(signal, stop);
  let code: number;
  try {
    code = await body();
  } catch (error) {
    if (error instanceof ScriptExit) {
      if (error.message !== '') process.stderr.write(`${error.message}\n`);
      code = error.code;
    } else {
      process.stderr.write(
        `${error instanceof Error ? (error.stack ?? error.message) : String(error)}\n`,
      );
      code = EXIT.red;
    }
  }
  if (shutdown.signal.aborted) process.stderr.write('interrupted\n');
  // process.exit drops what a slow reader has not taken yet: a CI log lost its verdict that way.
  const read = Promise.all([drained(process.stdout), drained(process.stderr)]);
  await Promise.race([read, cancelled()]);
  process.exit(shutdown.signal.aborted ? 130 : code);
}
