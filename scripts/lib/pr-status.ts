// A PR's verdict, in the vocabulary of lol's own pr_status tool (docs/idea/15-contracts.md § 3b),
// so this bootstrap helper and the product agree until the product replaces it:
//   green · pending · failing · infra · threads · unmergeable · stalled
// Pure: the caller reads GitHub, this decides.

import type { DzReview } from './dz';
import type { Check, FailedJob, PrView } from './gh';

export type Verdict =
  | 'green'
  | 'pending'
  | 'failing'
  | 'infra'
  | 'threads'
  | 'unmergeable'
  | 'stalled';

export interface PrFacts {
  readonly pr: PrView;
  readonly checks: readonly Check[];
  /** Failed Actions jobs of the failed checks, with their step counts. */
  readonly failedJobs: readonly FailedJob[];
  /** Check names branch protection requires (.dz/maintainer/maintainer.yml pr.required_checks). */
  readonly required: readonly string[];
  /** The repo is reviewed by developerz.ai: green needs its review of the current head. */
  readonly requireDz: boolean;
  /** The newest developerz.ai review body, undefined when it never reviewed this PR. */
  readonly dzBody: string | undefined;
  /** Parsed from dzBody; undefined when the body cannot be read. */
  readonly dz: DzReview | undefined;
  readonly unresolvedThreads: number;
  /** How long this wait has watched the current head. */
  readonly waitedMs: number;
}

export interface Status {
  readonly verdict: Verdict;
  readonly why: string;
}

const NO_CHECKS_STALL_MS = 15 * 60_000;
const PENDING_STALL_MS = 2 * 3_600_000;

export function prStatus(f: PrFacts): Status {
  if (f.pr.state === 'MERGED') return { verdict: 'green', why: 'merged' };
  if (f.pr.state === 'CLOSED') return { verdict: 'unmergeable', why: 'closed' };
  if (f.pr.mergeable === 'CONFLICTING')
    return { verdict: 'unmergeable', why: 'conflicts with the base' };

  const failed = f.checks.filter((c) => c.bucket === 'fail' || c.bucket === 'cancel');
  if (failed.length > 0) {
    // infra: every failed job recorded zero steps, i.e. it never ran: re-run it, nothing to fix.
    const infra = f.failedJobs.length > 0 && f.failedJobs.every((j) => j.steps === 0);
    return {
      verdict: infra ? 'infra' : 'failing',
      why: `${infra ? 'never ran' : 'failed'}: ${failed.map((c) => c.name).join(', ')}`,
    };
  }
  if (f.checks.length === 0) {
    return f.waitedMs >= NO_CHECKS_STALL_MS
      ? { verdict: 'stalled', why: 'no check registered on the head for 15 minutes' }
      : { verdict: 'pending', why: 'no check registered on the head yet' };
  }
  const pending = f.checks.filter((c) => c.bucket === 'pending');
  if (pending.length > 0) {
    return f.waitedMs >= PENDING_STALL_MS
      ? { verdict: 'stalled', why: `pending for 2 hours: ${pending.map((c) => c.name).join(', ')}` }
      : { verdict: 'pending', why: `running: ${pending.map((c) => c.name).join(', ')}` };
  }
  const missing = f.required.filter(
    (name) => !f.checks.some((c) => c.name === name && c.bucket === 'pass'),
  );
  if (missing.length > 0) {
    return {
      verdict: 'pending',
      why: `required, not passed on this head yet: ${missing.join(', ')}`,
    };
  }
  // developerz.ai takes part when the repo is configured for it, it has a check here, or it has
  // reviewed this PR before: then no review of this head yet means wait, never "not required".
  const dzActive =
    f.requireDz || f.dzBody !== undefined || f.checks.some((c) => c.name.includes('developerz.ai'));
  if (dzActive) {
    if (f.dzBody === undefined)
      return { verdict: 'pending', why: 'developerz.ai has not reviewed yet' };
    if (f.dz === undefined)
      return {
        verdict: 'threads',
        why: 'the developerz.ai review cannot be read: read it on the PR',
      };
    if (f.dz.head !== f.pr.head)
      return { verdict: 'pending', why: 'developerz.ai has not reviewed this head yet' };
    if (f.dz.critical + f.dz.major > 0) {
      return {
        verdict: 'threads',
        why: `developerz.ai: ${f.dz.critical} critical, ${f.dz.major} major on this head`,
      };
    }
    // The verdict counts too: without an approval it blocks even with clean counts.
    if (/changes requested|not approved/i.test(f.dz.verdict))
      return { verdict: 'threads', why: `developerz.ai: ${f.dz.verdict} on this head` };
  }
  if (f.unresolvedThreads > 0)
    return { verdict: 'threads', why: `${f.unresolvedThreads} unresolved review thread(s)` };
  return { verdict: 'green', why: 'every check passed, no open finding or thread' };
}

/** The exit code a verdict ends bin/pr-wait with: 0 green, 2 still pending, 1 anything else. */
export const exitFor = (v: Verdict): number => (v === 'green' ? 0 : v === 'pending' ? 2 : 1);
