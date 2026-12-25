import type { Problem } from '@web/protocol';
import { problemIn } from '../problem';

/** The refusal an act ends in; one that does not end in a refusal is its own answer. */
export const caught = async (act: () => unknown): Promise<Problem> => {
  try {
    return { code: 'ok', message: JSON.stringify(await act()) };
  } catch (thrown) {
    return problemIn(thrown) ?? { code: 'fault', message: String(thrown) };
  }
};
