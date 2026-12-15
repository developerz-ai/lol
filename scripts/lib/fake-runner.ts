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
    const result: RunResult = {
      code: reply.code ?? 0,
      stdout: options.logFile === undefined ? stdout : '',
      stderr: options.logFile === undefined ? stderr : '',
      timedOut: reply.timedOut ?? false,
      ms: 0,
    };
    if (options.logFile !== undefined) {
      mkdirSync(dirname(options.logFile), { recursive: true });
      writeFileSync(options.logFile, stdout + stderr);
    }
    return result;
  };
  return { run, calls };
}

/** argv as one string, for matching in handlers. */
export const line = (argv: readonly string[]): string => argv.join(' ');
