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

/**
 * undefined when the body lacks the head marker, or (older form) its verdict or counts line.
 *
 * The reviewer's current form has no verdict line in its text: what it decided is GitHub's
 * state for the review, `state` here. Only APPROVED is an approval; any other state blocks.
 * Its text is never read for a verdict, so no wording in the notes can turn into an approval.
 *
 * The older form carries `**Verdict: …**` and a counts line. Only an approval that finds
 * nothing may leave the counts out: the reviewer then writes just "0 finding(s)", or no number.
 */
export function parseDzReview(body: string, state?: string): DzReview | undefined {
  const head = /<!-- dz-reviewed-head: ([0-9a-f]{7,40}) -->/.exec(body)?.[1];
  if (head === undefined) return undefined;
  if (!/\*\*Verdict:/.test(body)) {
    if (state === undefined || state === '') return undefined;
    const verdict = state === 'APPROVED' ? 'Approved.' : 'Changes requested.';
    return { head, verdict, critical: 0, major: 0, minor: 0, nit: 0 };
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

/** True when the body carries the reviewer's head marker (it is a review, readable or not). */
export const isDzReview = (body: string): boolean => body.includes('dz-reviewed-head:');
