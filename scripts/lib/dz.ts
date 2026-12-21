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
 * undefined when the body lacks the head marker, the verdict line or the counts line (or, in the
 * reviewer's current form, one of its two verdict sentences). Only an
 * approval that finds nothing may leave the counts out: the reviewer then writes just
 * "0 finding(s)", or no number at all.
 */
export function parseDzReview(body: string): DzReview | undefined {
  const head = /<!-- dz-reviewed-head: ([0-9a-f]{7,40}) -->/.exec(body)?.[1];
  if (head === undefined) return undefined;
  // The reviewer's current form (2026-12-21): its first line is one of a few exact sentences,
  // findings below major only in a "N non-blocking finding(s)" summary. Blocking ones open threads.
  // A body that also carries the older verdict or counts line is conflicting: unreadable.
  const first = body
    .split('\n')
    .find((l) => l.trim() !== '' && !l.includes('dz-reviewed-head'))
    ?.trim();
  const sentences: Record<string, string> = {
    'No blocking problems found.': 'Approved.',
    'Needs changes before merge.': 'Changes requested.',
    'Not an approval. See the comments.': 'Changes requested.',
  };
  // Only standalone metadata lines count: notes may quote "Major 1" in passing.
  const older = body
    .split('\n')
    .map((l) => l.trim())
    .some(
      (l) =>
        /^\*\*Verdict: [^*]+\*\*$/.test(l) ||
        /^Critical \d+ · Major \d+ · Minor \d+ · Nit \d+$/.test(l),
    );
  if (first !== undefined && first in sentences) {
    if (older) return undefined;
    const below = Number(/(\d+) non-blocking finding\(s\)/.exec(body)?.[1] ?? '0');
    return { head, verdict: sentences[first] ?? '', critical: 0, major: 0, minor: below, nit: 0 };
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
