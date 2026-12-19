// What broke in one CI job, from its log: the bin/check stage that went red, and the cause, deduped
// and capped. Then whether a re-run can fix it (infra), a runner lacked a tool (setup), or the
// change is wrong (code). Pure and line by line: bin/ci-failures streams the log through it.

// biome-ignore lint/suspicious/noControlCharactersInRegex: ANSI colour codes are what it strips
const ANSI = /\x1b\[[0-9;?]*[A-Za-z]/g;
const STAMP = /^\uFEFF?\d{4}-\d\d-\d\dT[\d:.]+Z ?/;
/** The runner's checkout, and the build tree's relative way back to it. */
const CHECKOUT = /\/home\/runner\/work\/[^/\s]+\/[^/\s]+\/|(?<![\w/])(?:\.\.\/)+/g;

/** A raw job log line as the reader wants it: no BOM, timestamp or colour. */
export const cleanLine = (raw: string): string =>
  raw.replace(/\r$/, '').replace(STAMP, '').replace(ANSI, '');

/** Lines of cause a job shows at most: the log has the rest. */
export const CAUSE_CAP = 40;
const WIDTH = 240;

const COMPILER = /^\S+?:\d+(?::\d+)?: (?:fatal )?error: /;
const CATCH_FAILED = /^\S+?:\d+: FAILED:$/;
const CATCH_ASSERT = /^[A-Z_]+\(.*\)$/;
const SANITIZER = /^(?:==\d+==)?(?:WARNING|ERROR): \w+Sanitizer: |^\S+:\d+:\d+: runtime error: /;
const SANITIZER_SUMMARY = /^SUMMARY: \w+Sanitizer: /;
const FRAME = /^#\d+ /;
const CTEST_HEADER = 'The following tests FAILED:';
const CTEST_ENTRY = /^\d+ - .+/;
const STAGE = /^bin\/check: .*(?: is red after | refused to grade )/;
const SETUP_MISSING = /^bin\/setup: missing: /;
const GH_ERROR = /^##\[error\]/;
const EXIT_CODE = /Process completed with exit code (\d+)/;

export type JobClass = 'code' | 'infra' | 'setup';

/** Lines of the log that say the runner, the network or a registry failed, not the change. */
export const INFRA = [
  /failed to git show versions\/baseline\.json/i,
  /vcpkg.*(?:failed to fetch|error: .*(?:download|fetch|git))/i,
  /unable to access 'https:\/\/[^']*github[^']*'/i,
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

interface Group {
  readonly lines: string[];
}

/**
 * Fed a job's clean lines in order. Groups are deduped on their first line (trimmed): bin/check
 * prints the raw output, then its own digest of the same lines, and the first one has the context.
 */
export class Causes {
  private readonly groups: Group[] = [];
  private readonly seen = new Set<string>();
  private catchGroup: { group: Group; left: number; expansion: boolean } | undefined;
  private sanitizer: { group: Group; frames: string[]; lol: string[]; left: number } | undefined;
  private inCtest: Group | undefined;
  stage = '';
  exitCode: number | undefined;
  missing = false;
  canceled = false;
  infra = '';

  private open(head: string): Group | undefined {
    const key = head.trim();
    if (this.seen.has(key)) return undefined;
    this.seen.add(key);
    const group = { lines: [clip(head)] };
    this.groups.push(group);
    return group;
  }

  push(raw: string): void {
    const line = cleanLine(raw).replace(CHECKOUT, '');
    const text = line.trim();
    if (this.followCatch(text) || this.followSanitizer(text) || this.followCtest(text)) return;
    if (this.infra === '' && INFRA.some((re) => re.test(text))) this.infra = clip(text);
    if (STAGE.test(text)) this.stage = text;
    if (GH_ERROR.test(text)) {
      const message = text.replace(GH_ERROR, '');
      const code = EXIT_CODE.exec(message)?.[1];
      if (code !== undefined && this.exitCode === undefined) this.exitCode = Number(code);
      if (/The operation was canceled/i.test(message)) this.canceled = true;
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
      if (group !== undefined) this.catchGroup = { group, left: 4, expansion: false };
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

  /** A Catch2 failure: its assertion, and the value after "with expansion:". */
  private followCatch(text: string): boolean {
    const c = this.catchGroup;
    if (c === undefined) return false;
    c.left -= 1;
    const first = c.group.lines.length === 1;
    if (first && CATCH_ASSERT.test(text)) c.group.lines.push(`  ${clip(text)}`);
    else if (!first && !c.expansion && text === 'with expansion:') c.expansion = true;
    else if (c.expansion && c.left >= 0) {
      c.group.lines.push(`  ${clip(text)}`);
      this.catchGroup = undefined;
    } else {
      // Not the block's shape: the line is the next detector's.
      this.catchGroup = undefined;
      return false;
    }
    return true;
  }

  /** A sanitizer report: its first three frames in lol (else the first three), then SUMMARY. */
  private followSanitizer(text: string): boolean {
    const s = this.sanitizer;
    if (s === undefined) return false;
    s.left -= 1;
    if (FRAME.test(text)) {
      if (s.frames.length < 3) s.frames.push(text);
      if (s.lol.length < 3 && /\blol\b|src\/lol\//.test(text)) s.lol.push(text);
      return true;
    }
    if (SANITIZER_SUMMARY.test(text) || s.left <= 0) {
      const frames = s.lol.length > 0 ? s.lol : s.frames;
      s.group.lines.push(...frames.map((f) => `  ${clip(f)}`));
      if (SANITIZER_SUMMARY.test(text)) s.group.lines.push(`  ${clip(text)}`);
      this.sanitizer = undefined;
    }
    return true;
  }

  /** ctest's list of failed tests, one entry per line until the list ends. */
  private followCtest(text: string): boolean {
    if (this.inCtest === undefined) return false;
    if (CTEST_ENTRY.test(text)) {
      this.inCtest.lines.push(`  ${clip(text)}`);
      return true;
    }
    this.inCtest = undefined;
    return false;
  }

  /** The first line of every group, uncapped: what classify() weighs. */
  heads(): string[] {
    return this.groups.map((g) => g.lines[0] ?? '');
  }

  /** The cause, a line each, capped: a "… N more" line says what the cap left out. */
  lines(): string[] {
    const all = this.groups.flatMap((g) => g.lines);
    if (all.length <= CAUSE_CAP) return all;
    return [
      ...all.slice(0, CAUSE_CAP - 1),
      `… ${all.length - CAUSE_CAP + 1} more line(s) in the log`,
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
 * install it · infra: a re-run can pass (the job never ran or was cancelled without a failing step,
 * the runner was lost, a network or registry fetch failed while no test or compile failed).
 */
export function classify(job: JobFacts, c: Causes): { class: JobClass; why: string } {
  if (job.steps === 0) return { class: 'infra', why: 'never ran (no step recorded)' };
  if (c.missing || c.exitCode === 75 || /refused to grade/.test(c.stage))
    return { class: 'setup', why: 'a tool or precondition is missing (exit 75)' };
  const evidence = c
    .heads()
    .some(
      (l) => COMPILER.test(l) || CATCH_FAILED.test(l) || SANITIZER.test(l) || l === CTEST_HEADER,
    );
  if (!evidence && c.infra !== '') return { class: 'infra', why: c.infra };
  if (job.conclusion === 'cancelled' && job.failedSteps === 0)
    return { class: 'infra', why: 'cancelled without a failing step' };
  return { class: 'code', why: c.stage === '' ? 'a step failed' : c.stage };
}
