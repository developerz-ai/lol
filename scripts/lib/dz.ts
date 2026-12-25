// The developerz.ai review, from its body: the head it reviewed, its verdict line and finding
// counts. `<!-- dz-reviewed-head: SHA -->` is how the reviewer marks the commit it read.

export interface DzReview {
  readonly head: string;
  readonly verdict: string;
  readonly critical: number;
  readonly major: number;
  readonly minor: number;
  readonly nit: number;
}

/** Whatever does not approve blocks, and says which of them it is: a comment asks for no change. */
const verdictOf = (state: string): string => {
  if (state === 'APPROVED') return 'Approved.';
  if (state === 'CHANGES_REQUESTED') return 'Changes requested.';
  return `Not approved (${state.toLowerCase()}).`;
};

/**
 * undefined when the body lacks the head marker, or (older form) its verdict or counts line.
 *
 * What the reviewer decided is GitHub's state for the review, `state` here: when it is known
 * it decides alone. Only APPROVED is an approval; any other state blocks. The text is then
 * never read for a verdict, so no wording in it (a quoted verdict line included) can approve.
 *
 * Without a state, only the older text form is read: `**Verdict: …**` and a counts line. Only an approval that finds
 * nothing may leave the counts out: the reviewer then writes just "0 finding(s)", or no number.
 */
export function parseDzReview(body: string, state?: string): DzReview | undefined {
  const head = /<!-- dz-reviewed-head: ([0-9a-f]{7,40}) -->/.exec(body)?.[1];
  if (head === undefined) return undefined;
  // A known state decides alone: text that quotes a verdict line can never outvote it.
  if (state !== undefined && state !== '') {
    return { head, verdict: verdictOf(state), critical: 0, major: 0, minor: 0, nit: 0 };
  }
  const verdict = /\*\*Verdict: ([^*]+)\*\*/.exec(body)?.[1]?.trim();
  const counts = /Critical (\d+) · Major (\d+) · Minor (\d+) · Nit (\d+)/.exec(body);
  if (verdict === undefined) return undefined;
  if (counts === null) {
    const found = /(\d+) finding\(s\)/.exec(body)?.[1] ?? '0';
    const broken = /\b(Critical|Major|Minor|Nit) \d/.test(body); // a counts line, cut or reworded
    if (!/^approved\.?$/i.test(verdict) || Number(found) > 0 || broken) return undefined;
    return { head, verdict, critical: 0, major: 0, minor: 0, nit: 0 };
  }
  return {
    head,
    verdict,
    critical: Number(counts[1]),
    major: Number(counts[2]),
    minor: Number(counts[3]),
    nit: Number(counts[4]),
  };
}

/**
 * The commit whose verdict holds for this review's head as well, as the reviewer writes it when a
 * head brings nothing but the base branch: it comments then, and approves or refuses nothing anew.
 */
export const standsOn = (review: { body: string; state: string }): string | undefined =>
  review.state === 'COMMENTED'
    ? /^No new change to review: since `([0-9a-f]{7,40})` was reviewed, .*\bthat review's verdict stands for this head\b/m.exec(
        review.body,
      )?.[1]
    : undefined;

/** True when the body carries the reviewer's head marker (it is a review, readable or not). */
export const isDzReview = (body: string): boolean => body.includes('dz-reviewed-head:');
