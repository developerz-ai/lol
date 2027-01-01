// A refusal in words, for a place with room for one line.
import type { Problem } from '@web/protocol';
import { useT } from '../parts/text';

/** A relay that is older than the page answers what it does not know with this code. */
export const isOldRelay = ({ code }: Problem): boolean => code === 'invalid';

/** In the body of a component. */
export const usePlainWords = (): ((problem: Problem) => string) => {
  const t = useT();
  return (problem) =>
    isOldRelay(problem)
      ? t('tree.oldRelay')
      : [problem.message, problem.fix].filter(Boolean).join(' ');
};
