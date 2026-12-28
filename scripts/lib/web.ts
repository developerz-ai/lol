// The gate of web/ (the hub and the relay: an app with a stack of its own, docs/idea/19-web.md) as
// bin/check and CI see it: its parts, what each needs, and the document `x verify --json` answers
// with, read for a terminal. Pure: scripts/lib/web-stage.ts and scripts/web-gate.ts run things.

/** The files that only the web legs read: a change there breaks no C++ leg (ci-scope.ts). */
export const WEB_GATE_FILES: ReadonlySet<string> = new Set([
  'scripts/web-gate.ts',
  'scripts/lib/web-stage.ts',
  'scripts/lib/web.ts',
]);

/** What the tests of web/ read outside it: the mark is drawn there (web/apps/web/dev/pictures.ts). */
export const WEB_READS: ReadonlySet<string> = new Set([
  'docs/assets/logo-dark.svg',
  'docs/assets/logo-light.svg',
  'docs/assets/mark.svg',
]);

export const isWeb = (path: string): boolean => path.startsWith('web/');

/** Whether a change of `path` can turn web/'s gate red. */
export const breaksWeb = (path: string): boolean => isWeb(path) || WEB_READS.has(path);

/** One runner's slice of the gate: LOL_WEB_PART="<step>[,<step>…][ k/n]". */
export interface WebPart {
  readonly steps: readonly string[];
  /** The k-th of n slices of each step's test files. */
  readonly shard?: string;
}

/** The part, or undefined for a text that names none. */
export function parseWebPart(text: string): WebPart | undefined {
  const m = /^([a-z][a-z0-9-]*(?:,[a-z][a-z0-9-]*)*)(?: (\d+)\/(\d+))?$/.exec(text);
  if (m === null) return undefined;
  const steps = (m[1] ?? '').split(',');
  if (m[2] === undefined) return { steps };
  const [k, n] = [Number(m[2]), Number(m[3])];
  return k >= 1 && k <= n ? { steps, shard: `${k}/${n}` } : undefined;
}

/** `x verify`'s arguments for a part; the whole gate without one. */
export const verifyArgs = (part: WebPart | undefined): string[] =>
  part === undefined
    ? []
    : [
        '--only',
        part.steps.join(','),
        ...(part.shard === undefined ? [] : ['--shard', part.shard]),
      ];

/** What reads and compiles the source and starts nothing: the scoped gate's steps, before its tests. */
export const STATIC_STEPS = [
  'typecheck',
  'lint',
  'boundaries',
  'filesize',
  'package-shape',
  'errors',
] as const;

/** The steps whose tests find a Postgres in TEST_DATABASE_URL (`x verify plan`: needs database). */
const DATABASE_STEPS: ReadonlySet<string> = new Set(['unit', 'contract', 'job', 'live', 'e2e']);

export const needsDatabase = (part: WebPart | undefined): boolean =>
  part === undefined || part.steps.some((s) => DATABASE_STEPS.has(s));

export const needsBrowser = (part: WebPart | undefined): boolean =>
  part === undefined || part.steps.includes('e2e');

/** Where the e2e step finds a browser when CHROME_PATH names none (@ultimat3/scraping's own list). */
export const BROWSERS: Readonly<Record<string, readonly string[]>> = {
  linux: ['google-chrome', 'google-chrome-stable', 'chromium', 'chromium-browser'].map(
    (name) => `/usr/bin/${name}`,
  ),
  darwin: ['Google Chrome', 'Chromium', 'Microsoft Edge'].map(
    (name) => `/Applications/${name}.app/Contents/MacOS/${name}`,
  ),
};

/** KEY=value lines of web/docker/test-services.env. */
export function parseEnvFile(text: string): Record<string, string> {
  const env: Record<string, string> = {};
  for (const line of text.split('\n')) {
    const m = /^([A-Z][A-Z0-9_]*)=(.*)$/.exec(line);
    if (m?.[1] !== undefined) env[m[1]] = m[2] ?? '';
  }
  return env;
}

/** A test file by the suite it belongs to: `live` and `e2e` need a server or a browser. */
export const isUnitTest = (path: string): boolean =>
  /\.test\.tsx?$/.test(path) && !/\.(live|e2e)\.test\.tsx?$/.test(path);

/** The tests `x impact <file> --json` says the file reaches; undefined when it gives no answer. */
export function impactTests(json: string): string[] | undefined {
  const doc = lastJson(json);
  const data = doc?.['ok'] === true ? doc['data'] : undefined;
  const tests = (data as { tests?: unknown } | undefined)?.tests;
  if (!Array.isArray(tests)) return undefined;
  return tests.flatMap((t: { name?: unknown }) => (typeof t.name === 'string' ? [t.name] : []));
}

/** apps/<name> or packages/<name> of a path under web/. */
export const workspaceOf = (path: string): string | undefined =>
  /^((?:apps|packages)\/[^/]+)\//.exec(path)?.[1];

type Json = Readonly<Record<string, unknown>>;

/** The last line of an output, as the JSON object it must be. */
export function lastJson(text: string): Json | undefined {
  const line = text.trimEnd().split('\n').at(-1) ?? '';
  try {
    const doc = JSON.parse(line) as unknown;
    return typeof doc === 'object' && doc !== null && !Array.isArray(doc)
      ? (doc as Json)
      : undefined;
  } catch {
    return undefined;
  }
}

interface Finding {
  readonly code?: string;
  readonly cause?: string;
  readonly fix?: string;
  readonly at?: string;
}

interface VerifyStep {
  readonly name?: string;
  readonly ok?: boolean;
  readonly skipped?: boolean;
  readonly durationMs?: number;
  readonly findings?: readonly Finding[];
  readonly output?: string;
}

/** The last lines of a red step's own output that are shown. */
const OUTPUT_LINES = 40;
/** Of one failing test: so many from a message on, the source above it, and the last ones. */
const FROM_MESSAGE = 20;
const SOURCE = 8;
const LAST = 10;
/** How bun begins the message: `error: expect(received)…`, `TypeError: …`. */
const MESSAGE = /^(?:error|\w*Error): /;
/** Failing tests that are shown with all that bun says of them; the rest by name, in the summary. */
const FAILURES = 5;
/** Ends what bun says of one test: the lines before it, up to the last such line, are that test's. */
const RESULT = /^(?:\((?:pass|fail|skip|todo)\) |(?:::|##\[)(?:end)?group|\d+ tests? failed:)/;

/**
 * The end of what a step printed, and before it each failing test with its message: bun prints that
 * where the test ran, hundreds of lines before the summary, and a re-run replaces the only copy.
 */
const shownOf = (output: string): readonly string[] => {
  const lines = output.trimEnd().split('\n');
  const tail = lines.length - OUTPUT_LINES;
  const kept = new Set<number>();
  let from = 0;
  let failures = 0;
  for (const [at, line] of lines.entries()) {
    if (!RESULT.test(line)) continue;
    if (line.startsWith('(fail) ') && at > from && failures < FAILURES) {
      failures += 1;
      // The first and the last: what the test logs, or the text it compares, may look like one.
      const said = lines.slice(from, at).flatMap((each, i) => (MESSAGE.test(each) ? from + i : []));
      const begins = [said.at(0), said.at(-1), at - LAST].filter((each) => each !== undefined);
      for (const begin of begins) {
        const end = Math.min(at, begin + FROM_MESSAGE);
        for (let i = Math.max(from, begin - SOURCE); i <= end; i += 1) kept.add(i);
      }
    }
    from = at + 1;
  }
  return lines.filter((_, at) => at >= tail || kept.has(at));
};

const oneLine = (text: string): string => text.replace(/\s*\n\s*/g, ' ');

/** `error:` lines are what bin/check's digest and bin/ci-failures pick out of a log. */
const findingLine = (step: string, f: Finding): string =>
  oneLine(
    `web ${step}: error: ${f.at === undefined ? '' : `${f.at}: `}${f.code ?? '?'}: ${f.cause ?? ''} · fix: ${f.fix ?? '-'}`,
  );

/**
 * An `x verify --json` document for a reader: the red steps' output and then their findings, one
 * line each, last; or what ran and how long each took. undefined when it is no such document.
 */
export function verdictLines(doc: Json | undefined): string[] | undefined {
  if (doc?.['command'] !== 'verify' || !Array.isArray(doc['steps'])) return undefined;
  const steps = doc['steps'] as readonly VerifyStep[];
  const red = steps.filter((s) => s.ok !== true);
  const took = (s: VerifyStep): string =>
    s.skipped === true
      ? `${s.name} skipped`
      : `${s.name} ${((s.durationMs ?? 0) / 1000).toFixed(1)}s`;
  if (doc['ok'] === true && red.length === 0) return [`web: green: ${steps.map(took).join(', ')}`];
  const out: string[] = [];
  for (const s of red) {
    const output = s.output ?? '';
    if (output.trim() !== '') out.push(`--- web ${s.name}`, ...shownOf(output));
  }
  const found = red.flatMap((s) => (s.findings ?? []).map((f) => findingLine(s.name ?? '?', f)));
  // A refusal of x itself (a bad flag, a part that is no document) carries its findings beside the steps.
  const own = Array.isArray(doc['findings']) ? (doc['findings'] as readonly Finding[]) : [];
  const summary = typeof doc['summary'] === 'string' ? doc['summary'] : 'no summary';
  out.push(
    ...found,
    ...own.map((f) => findingLine('gate', f)),
    `web: error: red: ${red.map((s) => s.name).join(', ') || oneLine(summary)}`,
  );
  return out;
}
