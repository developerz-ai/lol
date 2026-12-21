// A Runner for tests: answers each command from a handler, records every call, and honours
// logFile the way the real one does. Tests never start gh, git remotes or builds.

import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname } from 'node:path';
import type { Runner, RunOptions, RunResult } from './exec';

export interface FakeReply {
  readonly code?: number;
  readonly stdout?: string;
  readonly stderr?: string;
  readonly timedOut?: boolean;
  /** Like a command that never started (127 from run): no log file is written. */
  readonly noLog?: boolean;
}

export type Handler = (argv: readonly string[], options: RunOptions) => FakeReply | undefined;

export interface FakeRunner {
  readonly run: Runner;
  readonly calls: (readonly string[])[];
}

/** Unhandled commands fail with 127, so a test notices a call it did not expect. */
export function fakeRunner(handler: Handler): FakeRunner {
  const calls: (readonly string[])[] = [];
  const run: Runner = async (argv, options = {}) => {
    calls.push(argv);
    const reply = handler(argv, options) ?? {
      code: 127,
      stderr: `fake: unexpected ${argv.join(' ')}`,
    };
    const stdout = reply.stdout ?? '';
    const stderr = reply.stderr ?? '';
    const logged = options.logFile !== undefined && reply.noLog !== true;
    const result: RunResult = {
      code: reply.code ?? 0,
      stdout: logged ? '' : stdout,
      stderr: logged ? '' : stderr,
      timedOut: reply.timedOut ?? false,
      ms: 0,
    };
    if (logged && options.logFile !== undefined) {
      mkdirSync(dirname(options.logFile), { recursive: true });
      writeFileSync(options.logFile, stdout + stderr);
    }
    return result;
  };
  return { run, calls };
}

/** argv as one string, for matching in handlers. */
export const line = (argv: readonly string[]): string => argv.join(' ');

/** What `gh api --paginate .../reviews --jq '... | @json'` prints for these reviews. */
export const reviewLines = (
  reviews: readonly { user: { login: string } | null; body: string; state?: string }[],
): string =>
  reviews
    .map((r) =>
      JSON.stringify({ login: r.user?.login ?? '', body: r.body, state: r.state ?? 'COMMENTED' }),
    )
    .join('\n');
