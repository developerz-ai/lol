// A refusal of a relay as an exception: the wire's `Problem`, whole.
import { defineError } from '@ultimat3/core/page';
import type { Problem } from '@web/protocol';
import { refusedIn } from './frames';

const RelayRefusal = defineError<Problem>({
  code: 'X_LOL_RELAY_REFUSED',
  title: 'The relay said no',
  offSocket: true,
  cause: (problem) => problem.message,
  fix: (problem) => problem.fix ?? 'read the cause: it is the relay speaking',
});

const problems = new WeakMap<object, Problem>();

/** What `Deck.call` rejects with; `problemOf` reads it. */
export const relayError = (problem: Problem): InstanceType<typeof RelayRefusal> => {
  const error = new RelayRefusal(problem);
  problems.set(error, problem);
  return error;
};

/** The words for anything caught around `Deck.call`: the relay's own, or what the browser said. */
export const problemOf = (error: unknown): Problem => {
  const known = typeof error === 'object' && error !== null ? problems.get(error) : undefined;
  if (known !== undefined) return known;
  return { code: 'unknown', message: error instanceof Error ? error.message : String(error) };
};

/** Whether a relay said this itself: asking again will not change its mind. */
export const isRefusal = (error: unknown): boolean =>
  typeof error === 'object' && error !== null && problems.has(error);

/** The relay's refusal in the body of an answer, `undefined` for anything else. */
export const refusalOf = (body: string): InstanceType<typeof RelayRefusal> | undefined => {
  try {
    const why = refusedIn(JSON.parse(body));
    return why === undefined || why.code === 'internal' ? undefined : relayError(why);
  } catch {
    // Not the relay: a proxy's page.
    return undefined;
  }
};
