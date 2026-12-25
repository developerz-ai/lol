// One error class for everything a member is told: it carries the wire's `Problem` as it is.
import { defineError } from '@ultimat3/core/page';
import type { Problem } from '@web/protocol';

const Refused = defineError<Problem>({
  code: 'X_LOL_REFUSED',
  title: 'the relay refused a request',
  offSocket: true,
  cause: (problem) => problem.message,
  fix: (problem) => problem.fix ?? 'bun test ./packages/relay/src/problem.test.ts',
  meta: (problem) => ({ problem }),
});

/** `throw refuse('offline', 'The server does not answer.')`: the page gets exactly this. */
export const refuse = (code: string, message: string, fix?: string) =>
  new Refused(fix === undefined ? { code, message } : { code, message, fix });

/** The problem in a thrown value, `null` when it is a fault of the relay and not a refusal. */
export const problemIn = (thrown: unknown): Problem | null =>
  Refused.is(thrown) ? (thrown.meta?.problem as Problem) : null;
