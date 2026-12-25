// A pull request's state in words, and which of many are out of the way.
import type { Pr } from '@web/protocol';
import type { DeckTranslator } from '../parts/text';

/** The words for a pull request's state; one the page does not know is shown as it came. */
export const prState = (t: DeckTranslator, state: string): string => {
  switch (state.toLowerCase()) {
    case 'merged':
      return t('session.pr.merged');
    case 'open':
      return t('session.pr.open');
    case 'closed':
      return t('session.pr.closed');
    case 'draft':
      return t('session.pr.draft');
    case 'asked to merge':
      return t('session.pr.asked');
    default:
      return state;
  }
};

/** So many that are over are still seen at a glance. */
const FEW = 5;

const isOver = ({ state }: Pr): boolean => ['merged', 'closed'].includes(state.toLowerCase());

export const foldPrs = (
  prs: readonly Pr[],
): { readonly folded: readonly Pr[]; readonly shown: readonly Pr[] } => {
  const over = prs.filter(isOver);
  return over.length <= FEW
    ? { folded: [], shown: prs }
    : { folded: over, shown: prs.filter((pr) => !isOver(pr)) };
};
