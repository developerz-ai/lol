// The CI legs, read from .github/workflows/ci.yml: one flow map per matrix line,
// `- { name: gcc-14, cc: gcc-14, cxx: g++-14, args: "--skip tidy" }`. bin/ci runs a leg from
// exactly this, so CI and the local reproduction cannot drift.

export interface Leg {
  readonly name: string;
  readonly cc: string;
  readonly cxx: string;
  /** bin/check's arguments, e.g. ["--skip", "tidy"]. */
  readonly args: readonly string[];
  /** LOL_TIDY_SHARD, "1/1" when the leg has none. */
  readonly shard: string;
  /** LOL_TEST_PART, the part of the unit tests' files it builds and runs; "1/1" is all of them. */
  readonly part: string;
  /** `nightly: true`: not on a PR or a push to main (scripts/lib/ci-scope.ts). */
  readonly nightly: boolean;
}

/** A leg of web/'s gate: bin/check --only web with LOL_WEB_PART=<part>. */
export interface WebLeg {
  readonly name: string;
  /** "<step>[,<step>...][ k/n]" (scripts/lib/web.ts parseWebPart). */
  readonly part: string;
}

/** A machine of the macos job: bin/test <args> with LOL_TEST_PART=<part>. */
export interface MacosLeg {
  /** What the job's name has in parentheses; its objects are `macos-<name>`. */
  readonly name: string;
  readonly part: string;
  readonly args: string;
  readonly nightly: boolean;
}

const LEG = /^\s+- \{ (.*) \}\s*$/;
const PAIR = /(name|macos|cc|cxx|args|shard|part|nightly): ("[^"]*"|[^,]*)/g;

const fieldsOf = (body: string): Map<string, string> =>
  new Map(
    [...body.matchAll(PAIR)].map((m) => [m[1] ?? '', (m[2] ?? '').replaceAll('"', '').trim()]),
  );

export function parseLegs(workflow: string): Leg[] {
  const legs: Leg[] = [];
  for (const text of workflow.split('\n')) {
    const body = LEG.exec(text)?.[1];
    if (body === undefined || !body.startsWith('name: ') || WEB_LEG.test(body)) continue;
    const fields = fieldsOf(body);
    const args = fields.get('args') ?? '';
    legs.push({
      name: fields.get('name') ?? '',
      cc: fields.get('cc') ?? '',
      cxx: fields.get('cxx') ?? '',
      args: args === '' ? [] : args.split(/\s+/),
      shard: fields.get('shard') ?? '1/1',
      part: fields.get('part') ?? '1/1',
      nightly: fields.get('nightly') === 'true',
    });
  }
  return legs;
}

const WEB_LEG = /^name: (web-[a-z0-9-]+), part: "([^"]+)"$/;

/** The web legs: `- { name: web-unit, part: "unit,contract,job" }`. */
export const parseWebLegs = (workflow: string): WebLeg[] =>
  workflow.split('\n').flatMap((text) => {
    const m = WEB_LEG.exec(LEG.exec(text)?.[1] ?? '');
    return m === null ? [] : [{ name: m[1] ?? '', part: m[2] ?? '' }];
  });

/** The macos job's machines: `- { macos: 1, part: 1/2, args: "" }`. */
export const parseMacosLegs = (workflow: string): MacosLeg[] =>
  workflow.split('\n').flatMap((text) => {
    const body = LEG.exec(text)?.[1];
    if (body === undefined || !body.startsWith('macos: ')) return [];
    const fields = fieldsOf(body);
    return [
      {
        name: fields.get('macos') ?? '',
        part: fields.get('part') ?? '1/1',
        args: fields.get('args') ?? '',
        nightly: fields.get('nightly') === 'true',
      },
    ];
  });

/** The top-level job ids under `jobs:`. */
export function jobIds(workflow: string): string[] {
  const jobs = workflow.split(/^jobs:\s*$/m)[1] ?? '';
  return [...jobs.matchAll(/^ {2}([a-z0-9_-]+):\s*$/gm)].map((m) => m[1] ?? '');
}

/** The text of job `id` under `jobs:`, up to the next job; '' when there is no such job. */
export function jobBody(workflow: string, id: string): string {
  return (
    workflow.split(new RegExp(`^ {2}${id}:\\s*$`, 'm'))[1]?.split(/^ {2}[a-z0-9_-]+:\s*$/m)[0] ?? ''
  );
}

/** The one-line `- run: …` commands of a job, in order (a multi-line `run: |` is not one). */
export const jobRuns = (workflow: string, id: string): string[] =>
  [...jobBody(workflow, id).matchAll(/^\s+- run: (.*)$/gm)].map((m) => m[1] ?? '');
