// Why a file is not shown: what the relay said, or a reason of the viewers' own, which the frame puts
// into words.
import { defineError } from '@ultimat3/core/page';
import type { Problem } from '@web/protocol';
import type look from '../../../../../../packages/i18n/catalogs/en/look.json';

/** The sentences under `look.why`. */
export type Reason = keyof typeof look.why;

interface Told {
  readonly reason?: Reason;
  readonly vars?: Readonly<Record<string, string>>;
  readonly problem?: Problem;
}

const NotShown = defineError<Told>({
  code: 'X_LOL_NOT_SHOWN',
  title: 'A file is not shown',
  offSocket: true,
  cause: ({ reason, problem }) => problem?.message ?? `the viewer gave up: ${reason}`,
  fix: () => 'download the file: the button for it stands in its head',
  meta: (told) => ({ told }),
});

/** `throw because('broken')` */
export const because = (reason: Reason, vars?: Told['vars']) =>
  new NotShown(vars === undefined ? { reason } : { reason, vars });

export const refused = (problem: Problem) => new NotShown({ problem });

/** What was told of it; anything else that was thrown is a file that its viewer cannot read. */
export const toldIn = (error: unknown): Told =>
  NotShown.is(error)
    ? ((error.meta as { told: Told } | undefined)?.told ?? {})
    : { reason: 'broken' };

export const codeIn = (error: unknown): string | undefined => {
  const { reason, problem } = toldIn(error);
  return problem?.code ?? reason;
};
