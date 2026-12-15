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

/**
 * Run a script body and exit with its code. A ScriptExit prints its message; anything else is a
 * bug in the script: its stack goes to stderr and the exit is 1, never a silent 0.
 */
export async function main(body: () => Promise<number>): Promise<never> {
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
  process.exit(code);
}
