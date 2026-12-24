// GitHub's hourly quotas (5,000 REST requests and as much GraphQL, shared by all that runs under one
// login: a team of agents spends them). When one is gone its calls fail, which is no answer about
// the PR: a call waits for the refill and is made again. What is left is read from the headers of an
// answer, not from `gh api rate_limit`: that one said 251 of 5,000 used while every REST call was
// refused with none remaining (2026-12-23).

import { existsSync, readFileSync } from 'node:fs';
import type { Runner, RunOptions, RunResult } from './exec';
import { EXIT, ScriptExit, shutdown } from './exit';

const GONE = /API rate limit (?:already )?exceeded/i;

/** Waits for a refill that did not come: after this many the failure is told as it is. */
const WAITS = 3;

/** Past the refill: GitHub's clock is not ours, and all who wait should not ask in one second. */
const margin = (): number => 3_000 + Math.random() * 20_000;

/** Ends early on Ctrl-C, and then the script too. */
async function pause(ms: number): Promise<void> {
  await new Promise<void>((resolve) => {
    const timer = setTimeout(resolve, ms);
    const stop = (): void => {
      clearTimeout(timer);
      resolve();
    };
    if (shutdown.signal.aborted) stop();
    else shutdown.signal.addEventListener('abort', stop, { once: true });
  });
  if (shutdown.signal.aborted) throw new ScriptExit(130, '');
}

export interface Patience {
  /** What the caller's deadline still leaves, in ms; undefined: no deadline. */
  readonly left?: () => number | undefined;
  readonly now?: () => number;
  readonly sleep?: (ms: number) => Promise<void>;
  /** Where the wait is told (stderr). */
  readonly say?: (text: string) => void;
}

export interface Quota {
  readonly api: 'REST' | 'GraphQL';
  readonly remaining: number;
  /** When it is whole again, in ms. */
  readonly reset: number;
}

/** Both quotas, one request each (none when it is gone); without the ones GitHub does not tell. */
export async function quotas(run: Runner): Promise<Quota[]> {
  const ask = async (api: Quota['api'], ...what: string[]): Promise<Quota[]> => {
    const { stdout } = await run(['gh', 'api', '-i', ...what]);
    const header = (name: string): number =>
      Number(new RegExp(`^x-ratelimit-${name}: *(\\d+)`, 'im').exec(stdout)?.[1] ?? Number.NaN);
    const [remaining, reset] = [header('remaining'), header('reset') * 1000];
    return Number.isNaN(remaining + reset) ? [] : [{ api, remaining, reset }];
  };
  const both = [ask('REST', 'user'), ask('GraphQL', 'graphql', '-f', 'query={viewer{login}}')];
  return (await Promise.all(both)).flat();
}

/** `12:04`, in UTC. */
export const utcClock = (ms: number): string => new Date(ms).toISOString().slice(11, 16);

/** What a failed call said: a command that logs to a file said it there. */
const said = (r: RunResult, o: RunOptions): string =>
  o.logFile !== undefined && existsSync(o.logFile)
    ? readFileSync(o.logFile, 'utf8').slice(0, 4096)
    : r.stderr + r.stdout;

/** `run`, whose gh calls outlast an empty quota. */
export function patient(run: Runner, p: Patience = {}): Runner {
  const now = p.now ?? Date.now;
  const sleep = p.sleep ?? pause;
  const say = p.say ?? ((text) => void process.stderr.write(text));
  /** When the used-up quota refills; a minute from now when GitHub does not say. */
  const refill = async (): Promise<number> => {
    const gone = (await quotas(run)).filter((q) => q.remaining === 0).map((q) => q.reset);
    const at = Math.max(...gone, 0);
    return at > now() ? at : now() + 60_000;
  };
  return async (argv, options = {}) => {
    for (let waits = 0; ; waits += 1) {
      const left = p.left?.();
      const bounded =
        waits > 0 && left !== undefined ? { ...options, timeoutMs: Math.max(1, left) } : options;
      const result = await run(argv, bounded);
      const gone = argv[0] === 'gh' && result.code !== 0 && GONE.test(said(result, options));
      if (!gone || waits === WAITS) return result;
      const at = await refill();
      const what = `GitHub's hourly request quota is used up; it refills at ${utcClock(at)} UTC`;
      const wait = at - now() + margin();
      const budget = p.left?.();
      if (budget !== undefined && wait >= budget)
        throw new ScriptExit(
          EXIT.timeout,
          `${what}, after this command's timeout: nothing is known about the PR, ask again then`,
        );
      say(`${what}: waiting\n`);
      await sleep(wait);
    }
  };
}
