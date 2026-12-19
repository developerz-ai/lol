// What broke in one CI job, from its log: the bin/check stage that went red, and the cause, deduped
// and capped. Then whether a re-run can fix it (infra), a runner lacked a tool (setup), or the
// change is wrong (code). Pure and line by line: bin/ci-failures streams the log through it.

import { printable } from './terminal';

const STAMP = /^\uFEFF?\d{4}-\d\d-\d\dT[\d:.]+Z ?/;
/** The runner's checkout, and the build tree's relative way back to it. */
const CHECKOUT = /\/home\/runner\/work\/[^/\s]+\/[^/\s]+\/|(?<![\w/])(?:\.\.\/)+/g;

/**
 * A raw job log line as the reader wants it: no BOM or timestamp, no escape sequence (colour, OSC)
 * and no other control character (escaped): a log is someone else's text on our terminal.
 */
export const cleanLine = (raw: string): string =>
  printable(raw.replace(/\r$/, '').replace(STAMP, ''));

/** Lines of cause a job shows at most: the log has the rest. */
export const CAUSE_CAP = 40;
const WIDTH = 240;

const COMPILER = /^\S+?:\d+(?::\d+)?: (?:fatal )?error: /;
const CATCH_FAILED = /^\S+?:\d+: FAILED:$/;
const CATCH_ASSERT = /^[A-Z_]+\(.*\)$/;
/** What ends an expansion besides its blank line: the next section of the block, a rule, a stage. */
const CATCH_END = /^(?:with |explicitly )[\w ]*:$|^-{10,}$|^\.{10,}$|^bin\/check: |^##\[/;
const SANITIZER = /^(?:==\d+==)?(?:WARNING|ERROR): \w+Sanitizer: |^\S+:\d+:\d+: runtime error: /;
const SANITIZER_SUMMARY = /^SUMMARY: \w+Sanitizer: /;
const FRAME = /^#\d+ /;
const CTEST_HEADER = 'The following tests FAILED:';
const CTEST_ENTRY = /^\d+ - .+/;
const STAGE = /^bin\/check: .*(?: is red after | refused to grade )/;
/** A line that ends any report in progress: a stage verdict or a GitHub annotation. */
const BOUNDARY = /^bin\/check: |^##\[/;
const SETUP_MISSING = /^bin\/setup: missing: /;
const GH_ERROR = /^##\[error\]/;
const EXIT_CODE = /Process completed with exit code (\d+)/;

export type JobClass = 'code' | 'infra' | 'setup';

/**
 * Lines that say the runner, the network or a package registry failed, not the change: a
 * transport error or a retryable status, never a bare URL (a 404 on a mistyped dependency is the
 * change's).
 */
export const INFRA = [
  /failed to git show versions\/baseline\.json/i,
  /unable to access '[^']*': (?:SSL|TLS|Could not resolve|Failed to connect|Connection|Operation timed out|.*\b(?:timed? ?out|reset)\b|The requested URL returned error: 5\d\d)/i,
  /Could not resolve host/i,
  /\b(?:SSL|TLS) (?:connection|handshake) time(?:d )?out/i,
  /\bConnection (?:timed out|reset by peer)\b/i,
  /\bETIMEDOUT\b|\bECONNRESET\b|\bEAI_AGAIN\b/,
  /\bHTTP\/?\S* (?:502|503|504)\b|\b50[234] (?:Bad Gateway|Service Unavailable|Gateway Time-?out)\b/i,
  /The runner has received a shutdown signal/i,
  /lost communication with the server/i,
  /The hosted runner .* lost/i,
  /No space left on device/i,
];

/** Heads that prove the change failed: a compile, a test or a sanitizer. */
const EVIDENCE = (head: string): boolean =>
  COMPILER.test(head) || CATCH_FAILED.test(head) || SANITIZER.test(head) || head === CTEST_HEADER;

/** Heads remembered for dedupe once the cause is full: enough for the digest's repeats. */
const SEEN_CAP = 1000;
/** Lines one report keeps: a Catch2 expansion, a ctest list. */
const GROUP_CAP = 12;

interface Group {
  readonly lines: string[];
}

/**
 * Fed a job's clean lines in order. Groups are deduped on their first line (trimmed): bin/check
 * prints the raw output, then its own digest of the same lines, and the first one has the context.
 * Memory is bounded by the caps, not the log: past CAUSE_CAP lines a new cause is only counted,
 * and whether the log proved a code failure is kept apart from what is shown.
 */
export class Causes {
  private readonly groups: Group[] = [];
  private readonly seen = new Set<string>();
  private stored = 0;
  private omitted = 0;
  private catchGroup: { group: Group; left: number; expansion: boolean } | undefined;
  private sanitizer: { group: Group; frames: string[]; lol: string[]; left: number } | undefined;
  private inCtest: Group | undefined;
  stage = '';
  exitCode: number | undefined;
  missing = false;
  infra = '';
  /** A compile, test or sanitizer failure was seen, shown or not. */
  evidence = false;

  /** A new cause: undefined when it repeats one, or when the cause is full (then counted). */
  private open(head: string): Group | undefined {
    const key = head.trim();
    if (EVIDENCE(key)) this.evidence = true;
    if (this.seen.has(key)) return undefined;
    if (this.stored >= CAUSE_CAP) {
      if (this.seen.size < SEEN_CAP) this.seen.add(key);
      this.omitted += 1;
      return undefined;
    }
    this.seen.add(key);
    const group = { lines: [clip(head)] };
    this.groups.push(group);
    this.stored += 1;
    return group;
  }

  private add(group: Group, text: string): void {
    if (group.lines.length >= GROUP_CAP) return;
    group.lines.push(`  ${clip(text)}`);
    this.stored += 1;
  }

  push(raw: string): void {
    const text = cleanLine(raw).replace(CHECKOUT, '').trim();
    if (this.followCatch(text) || this.followSanitizer(text) || this.followCtest(text)) return;
    if (this.infra === '' && INFRA.some((re) => re.test(text))) this.infra = clip(text);
    if (STAGE.test(text)) this.stage = text;
    if (GH_ERROR.test(text)) {
      const message = text.replace(GH_ERROR, '');
      const code = EXIT_CODE.exec(message)?.[1];
      if (code !== undefined && this.exitCode === undefined) this.exitCode = Number(code);
      this.open(message);
      return;
    }
    if (SETUP_MISSING.test(text)) {
      this.missing = true;
      this.open(text);
      return;
    }
    if (CATCH_FAILED.test(text)) {
      const group = this.open(text);
      if (group !== undefined) this.catchGroup = { group, left: GROUP_CAP, expansion: false };
      return;
    }
    if (SANITIZER.test(text)) {
      const group = this.open(text);
      if (group !== undefined) this.sanitizer = { group, frames: [], lol: [], left: 400 };
      return;
    }
    if (text === CTEST_HEADER) {
      this.inCtest = this.open(text);
      return;
    }
    if (COMPILER.test(text)) this.open(text);
  }

  /**
   * A Catch2 failure: its assertion, then after "with expansion:" every line up to the blank line
   * that ends the block (both operands and the operator, a multi-line string included).
   */
  private followCatch(text: string): boolean {
    const c = this.catchGroup;
    if (c === undefined) return false;
    c.left -= 1;
    const first = c.group.lines.length === 1;
    if (first && CATCH_ASSERT.test(text)) this.add(c.group, text);
    else if (!first && !c.expansion && text === 'with expansion:') c.expansion = true;
    else if (c.expansion && text !== '' && !CATCH_END.test(text) && !CATCH_FAILED.test(text)) {
      this.add(c.group, text);
      if (c.left <= 0) this.catchGroup = undefined;
    } else {
      // The block ended, or was not the block's shape: the line is the next detector's.
      this.catchGroup = undefined;
      return text === '' && c.expansion;
    }
    return true;
  }

  /**
   * A sanitizer report: its first three frames in lol (else the first three), then SUMMARY. A
   * report without one (UBSan's) ends at the next stage line or annotation, which is read as usual.
   */
  private followSanitizer(text: string): boolean {
    const s = this.sanitizer;
    if (s === undefined) return false;
    s.left -= 1;
    if (FRAME.test(text)) {
      if (s.frames.length < 3) s.frames.push(text);
      if (s.lol.length < 3 && /\blol\b|src\/lol\//.test(text)) s.lol.push(text);
      return true;
    }
    const summary = SANITIZER_SUMMARY.test(text);
    const ends = BOUNDARY.test(text) || SANITIZER.test(text);
    if (summary || ends || s.left <= 0) {
      for (const f of s.lol.length > 0 ? s.lol : s.frames) this.add(s.group, f);
      if (summary) this.add(s.group, text);
      this.sanitizer = undefined;
      return !ends;
    }
    return true;
  }

  /** ctest's list of failed tests, one entry per line until the list ends. */
  private followCtest(text: string): boolean {
    if (this.inCtest === undefined) return false;
    if (CTEST_ENTRY.test(text)) {
      if (this.inCtest.lines.length >= GROUP_CAP) this.omitted += 1;
      else this.add(this.inCtest, text);
      return true;
    }
    this.inCtest = undefined;
    return false;
  }

  /** The cause, a line each, capped: a "… N more" line says what the cap left out. */
  lines(): string[] {
    const all = this.groups.flatMap((g) => g.lines);
    const over = Math.max(0, all.length - CAUSE_CAP) + this.omitted;
    if (over === 0) return all;
    const shown = all.slice(0, CAUSE_CAP - 1);
    return [
      ...shown,
      `… ${all.length - shown.length + this.omitted} more cause line(s) in the log`,
    ];
  }
}

const clip = (text: string): string =>
  text.length > WIDTH ? `${text.slice(0, WIDTH - 1)}…` : text;

export interface JobFacts {
  /** GitHub's conclusion: failure · cancelled · timed_out · … */
  readonly conclusion: string;
  /** Steps the job recorded, and how many of them failed. */
  readonly steps: number;
  readonly failedSteps: number;
}

/**
 * code: the change is wrong · setup: a tool is missing on the runner (exit 75), a re-run will not
 * install it · infra: a re-run can pass: the job never ran, the runner was lost, a network or
 * registry fetch failed, or it was cancelled without a failing step; each only while no compile,
 * test or sanitizer failure is in the log.
 */
export function classify(job: JobFacts, c: Causes): { class: JobClass; why: string } {
  if (job.steps === 0) return { class: 'infra', why: 'never ran (no step recorded)' };
  if (c.missing || c.exitCode === 75 || /refused to grade/.test(c.stage))
    return { class: 'setup', why: 'a tool or precondition is missing (exit 75)' };
  if (!c.evidence && c.infra !== '') return { class: 'infra', why: c.infra };
  if (!c.evidence && job.conclusion === 'cancelled' && job.failedSteps === 0)
    return { class: 'infra', why: 'cancelled without a failing step' };
  return { class: 'code', why: c.stage === '' ? 'a step failed' : c.stage };
}
