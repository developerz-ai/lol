// The pull request of what is checked out in a folder, as `gh` there tells it. That asks GitHub, so
// it is done for one folder of a server at a time, and once for all who ask for the same one.
import type { Pr } from '@web/protocol';
import { makeSlots } from './bounds';
import { type Fields, fields, list, parse, readPrs, text } from './read';
import { checked, type Runs } from './refusal';
import script from './scripts/pr.sh' with { type: 'text' };

/** A pull request with some hundred checks. */
const ANSWER = 512 * 1024;
const WAITING = 20;

/** Passed over, as GitHub itself does: a check that was left out does not stand in the way. */
const FINE: ReadonlySet<string> = new Set(['SUCCESS', 'NEUTRAL', 'SKIPPED']);
const OPEN: ReadonlySet<string> = new Set(['', 'PENDING', 'EXPECTED', 'STALE']);

/** A run has an end once it is `COMPLETED`; what another service reports has only a state. */
const endOf = (check: Fields | null): string =>
  text(check?.conclusion) || (text(check?.status) === null ? (text(check?.state) ?? '') : '');

const checksOf = (value: unknown): Pr['checks'] => {
  const ends = list(value).map((each) => endOf(fields(each)));
  if (ends.length === 0) return undefined;
  if (ends.some((end) => !FINE.has(end) && !OPEN.has(end))) return 'failed';
  return ends.some((end) => OPEN.has(end)) ? 'running' : 'passed';
};

export const readPr = (out: string): Pr | null => {
  const raw = parse(out);
  const state = text(raw?.state)?.toLowerCase() ?? '';
  if (raw === null || !['open', 'merged', 'closed'].includes(state)) return null;
  const isDraft = state === 'open' && raw.isDraft === true;
  const [pr] = readPrs([{ ...raw, state: isDraft ? 'draft' : state }]);
  const checks = checksOf(raw.statusCheckRollup);
  return pr === undefined ? null : { ...pr, ...(checks === undefined ? {} : { checks }) };
};

export const prsOf = (line: Runs): ((dir: string) => Promise<Pr | null>) => {
  const slots = makeSlots(1, WAITING);
  const asked = new Map<string, Promise<Pr | null>>();
  return async (dir) => {
    const args = [checked(dir)];
    const answer =
      asked.get(dir) ??
      slots
        .use(() => line.run(script, { args, max: ANSWER }))
        .then(({ code, out }) => (code === 0 ? readPr(out) : null))
        .finally(() => asked.delete(dir));
    asked.set(dir, answer);
    return answer;
  };
};
