// The sentences of the viewers: part of their script, as the deck's are part of the deck's.
import type { Translator } from '@ultimat3/i18n';
import type { AppCatalog } from '@web/i18n';
import type { Problem } from '@web/protocol';
import { asSeen } from '../../parts/from-relay';
import { toldIn } from './errors';

export type LookTranslator = Translator<AppCatalog>;

/** What went wrong, in the relay's words or in ours. */
export const problemIn = (t: LookTranslator, error: unknown): Problem => {
  const { problem, reason = 'broken', vars } = toldIn(error);
  // A name in it can come from the file.
  return problem ?? { code: reason, message: asSeen(t(`look.why.${reason}`, vars as never)) };
};
