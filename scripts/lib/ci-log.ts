// What broke in one CI job, from its log: the bin/check stage that went red, the cause, deduped and
// capped, and the log's last lines. It says what the log shows, never whether a re-run would pass:
// that is the reader's call. Pure and line by line: bin/ci-failures streams the log through it.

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

const COMPILER = /^\S+?:\d+(?::\d+)?: (?:fatal |internal compiler )?error: /;
const CATCH_FAILED = /^\S+?:\d+: FAILED:$/;
const CATCH_ASSERT = /^[A-Z_]+\(.*\)$/;
/** What ends an expansion besides its blank line: the next section of the block, a rule, a stage. */
const CATCH_END = /^(?:with |explicitly )[\w ]*:$|^-{10,}$|^\.{10,}$|^bin\/check: |^##\[/;
const SANITIZER =
  /^(?:==\d+== ?)?(?:WARNING|ERROR): (?:\w+Sanitizer|libFuzzer): |^\S+:\d+:\d+: runtime error: /;
const SANITIZER_SUMMARY = /^SUMMARY: (?:\w+Sanitizer|libFuzzer): /;
/** ci/fuzz.sh: the target, its input, and where both are. */
const FUZZ_CRASH = /^fuzz: \S+ crashed: /;
const FRAME = /^#\d+ /;
const CTEST_HEADER = 'The following tests FAILED:';
const CTEST_ENTRY = /^\d+ - .+/;
/** Bun's test runner: the error first, and the test it belongs to only after it. */
const BUN_ERROR = /^(?:error|[A-Z]\w*Error): /;
const BUN_DETAIL = /^(?:Expected|Received|[-+] )/;
const BUN_FRAME = /^at .*:\d+:\d+\)?$/;
const BUN_TEST = /^\((pass|fail|skip|todo)\) (.+?)(?: \[[\d.]+m?s\])?$/;
const BUN_WHY = /^\^ /;
const STAGE = /^bin\/check: .*(?: is red after | refused to grade )/;
/** A line that ends any report in progress: a stage verdict or a GitHub annotation. */
const BOUNDARY = /^bin\/check: |^##\[/;
const SETUP_MISSING = /^bin\/setup: missing: /;
const GH_ERROR = /^##\[error\]/;
/** The runner's own lines, and those a step begins with: `Run …`, its inputs, its environment. */
const RUNNER = /^##\[/;
const STEP_BEGINS = /^##\[group\]Run /;
const GROUP_ENDS = /^##\[endgroup\]/;

/** The runner's word for a red step: that it is red, not why. */
export const saysNothing = (cause: string): boolean =>
  /^Process completed with exit code \d+\.$/.test(cause);

/** Heads remembered for dedupe once the cause is full: enough for the digest's repeats. */
const SEEN_CAP = 1000;
/** A diagnostic is told apart by its first characters: a key never holds a whole long line. */
const KEY_CHARS = 300;
/** A raw line is read up to this long: a megabyte-long line costs no more than this. */
const LINE_CHARS = 4096;
/** The log's last lines kept. */
const TAIL = 15;
/** Lines one report keeps: a Catch2 expansion, a ctest list. */
const GROUP_CAP = 12;

interface Group {
  readonly lines: string[];
}

/**
 * Fed a job's clean lines in order. Groups are deduped on their first line (trimmed): bin/check
 * prints the raw output, then its own digest of the same lines, and the first one has the context.
 * Memory is bounded by the caps, not the log: past CAUSE_CAP lines a new cause is only counted.
 */
export class Causes {
  private readonly groups: Group[] = [];
  private readonly seen = new Set<string>();
  private stored = 0;
  private omitted = 0;
  private catchGroup: { group: Group; left: number; expansion: boolean } | undefined;
  private sanitizer: { group: Group; frames: string[]; lol: string[]; left: number } | undefined;
  private inCtest: Group | undefined;
  /** What Bun said since its last test: the next (fail) line is whose it is. */
  private bunError: { lines: string[]; framed: boolean; note?: Group } | undefined;
  private bunFailed: Group | undefined;
  /** The indented lines just read: before a red stage's verdict they are bin/check's digest of it. */
  private digest: string[] = [];
  stage = '';
  /** The last lines the step printed itself (clipped), for a cause no extractor recognised. */
  private last: string[] = [];
  /** Those of the first step that went red: more steps follow it (a cache is saved). */
  private red: readonly string[] | undefined;
  private stepBegins = false;

  /** A new cause: undefined when it repeats one, or when the cause is full (then counted). */
  private open(head: string): Group | undefined {
    const key = head.trim().slice(0, KEY_CHARS);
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
    const line = cleanLine(raw.slice(0, LINE_CHARS)).replace(CHECKOUT, '');
    const text = line.trim();
    this.keepLast(text);
    if (this.followCatch(text) || this.followSanitizer(text) || this.followCtest(text)) return;
    this.followBun(line, text);
    if (STAGE.test(text)) {
      this.stage = text;
      // A stage whose output no extractor knows (the public tree, biome, a linter): its own digest.
      if (this.stored === 0) {
        const [head, ...rest] = this.digest;
        const group = head === undefined ? undefined : this.open(head);
        if (group !== undefined) for (const l of rest) this.add(group, l);
      }
    }
    this.digest = line.startsWith('  ') ? [...this.digest, text].slice(-GROUP_CAP) : [];
    if (GH_ERROR.test(text)) {
      const note = this.open(text.replace(GH_ERROR, ''));
      if (this.bunError !== undefined && note !== undefined) this.bunError.note ??= note;
      return;
    }
    if (SETUP_MISSING.test(text)) {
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
    if (COMPILER.test(text) || FUZZ_CRASH.test(text)) this.open(text);
  }

  private keepLast(text: string): void {
    if (STEP_BEGINS.test(text)) {
      this.last = [];
      this.stepBegins = true;
    } else if (GROUP_ENDS.test(text)) this.stepBegins = false;
    else if (GH_ERROR.test(text) && saysNothing(text.replace(GH_ERROR, '')))
      this.red ??= [...this.last];
    if (text === '' || this.stepBegins || RUNNER.test(text)) return;
    this.last.push(clip(text));
    if (this.last.length > TAIL) this.last.shift();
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

  /**
   * A failed Bun test: its name, then the error, what was expected and received, and the first line
   * of ours in the stack. In CI Bun annotates the error too, before it names the test: that group
   * becomes the test's, and stays as it is when no test follows (an error outside of one). It only
   * looks: Bun's own lines are not indented, and an indented one is some stage's digest.
   */
  private followBun(line: string, text: string): void {
    if (this.bunFailed !== undefined && BUN_WHY.test(text)) this.add(this.bunFailed, text);
    const ended = BUN_TEST.exec(line);
    if (ended !== null) {
      this.bunFailed = ended[1] === 'fail' ? this.bunTest(`(fail) ${ended[2]}`) : undefined;
      this.bunError = undefined;
      return;
    }
    if (BUN_ERROR.test(line)) this.bunError = { lines: [text], framed: false };
    const said = this.bunError;
    if (said === undefined || said.lines.includes(text)) return;
    const frame = !said.framed && BUN_FRAME.test(text) && !text.includes('node_modules/');
    if (frame) said.framed = true;
    // Two places are kept: the test's name goes first, and a long diff must not push out the frame.
    if (frame || (BUN_DETAIL.test(line) && said.lines.length < GROUP_CAP - 2))
      said.lines.push(text);
  }

  private bunTest(head: string): Group | undefined {
    const key = head.slice(0, KEY_CHARS);
    const group = this.seen.has(key) ? undefined : (this.bunError?.note ?? this.open(head));
    if (group === undefined) return undefined;
    this.seen.add(key);
    group.lines[0] = clip(head);
    for (const line of this.bunError?.lines ?? []) this.add(group, line);
    return group;
  }

  /** The last non-empty lines, at most TAIL, of the step that went red, else of the log. */
  tail(): string[] {
    return [...(this.red ?? this.last)];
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

/** Catch2's rules around a case's name, and ctest's entry for a red one. */
const CATCH_RULE = /^-{79}$/;
const CTEST_RED = /^\d+ - (.+) \((?:Failed|Timeout|SEGFAULT|Subprocess aborted)\)/;
/** What the e2e suite's names begin with in ctest alone (CMakeLists.txt). */
const CTEST_PREFIX = /^e2e\//;

/** Catch2 breaks a long name at a space, or after one of these inside a word: `on the re-`, `send`. */
const BROKEN_WORD = /\S[-/\\=&+*]$/;

/**
 * The names of the tests that failed in one job, fed its raw lines in order: ctest's list, Bun's
 * (fail) lines, and from a Catch2 shard, which has no list, the name above each FAILED.
 */
export class FailedTests {
  private readonly listed = new Set<string>();
  private readonly shown = new Set<string>();
  private inList = false;
  /** The Catch2 case the log is in, and which part of its block. */
  private block: { name: string; at: 'name' | 'sections' | 'body' } | undefined;

  push(raw: string): void {
    const line = cleanLine(raw.slice(0, LINE_CHARS)).replace(CHECKOUT, '');
    const text = line.trim();
    if (this.inList) {
      const red = CTEST_RED.exec(text)?.[1]?.replace(CTEST_PREFIX, '');
      if (red !== undefined) this.listed.add(red);
      this.inList = CTEST_ENTRY.test(text);
    }
    if (text === CTEST_HEADER) this.inList = true;
    const bun = BUN_TEST.exec(line);
    if (bun?.[1] === 'fail' && bun[2] !== undefined) this.listed.add(bun[2]);
    this.followBlock(line, text);
  }

  /**
   * A Catch2 block: a rule, the case's name, the sections it was in, a rule, then what failed. The
   * name is broken at 80 columns, and goes on at the first one or under the word after "module: ";
   * a section is two columns in.
   */
  private followBlock(line: string, text: string): void {
    const b = this.block;
    const rule = CATCH_RULE.test(text);
    if (b === undefined || b.at === 'body') {
      if (rule) this.block = { name: '', at: 'name' };
      // Not indented: bin/check's digest of the same lines is, and comes after every block.
      else if (b !== undefined && CATCH_FAILED.test(line)) this.shown.add(b.name);
    } else if (rule) b.at = 'body';
    else if (/^ {2}\S/.test(line)) b.at = 'sections';
    else if (b.at === 'name')
      b.name = `${b.name}${BROKEN_WORD.test(b.name) ? '' : ' '}${text}`.trim();
    // A rule of something else: no name is this long.
    if (this.block !== undefined && this.block.name.length > LINE_CHARS) this.block = undefined;
  }

  names(): string[] {
    return [...(this.listed.size > 0 ? this.listed : this.shown)];
  }
}

const clip = (text: string): string =>
  text.length > WIDTH ? `${text.slice(0, WIDTH - 1)}…` : text;
