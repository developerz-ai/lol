// Flag parsing for the bin/ scripts. Deliberately tiny: `--key value`, `--key=value`, `--flag`,
// `-h`, and positionals. `booleans` names the flags that never take a value: without it
// `--prune report.txt` is ambiguous and the greedy reading eats a positional.

import { usage } from './exit';

export interface Args {
  readonly positional: readonly string[];
  readonly flags: ReadonlyMap<string, string | true>;
}

export function parseArgs(argv: readonly string[], booleans: readonly string[] = []): Args {
  const isBool = new Set([...booleans, 'help']);
  const positional: string[] = [];
  const flags = new Map<string, string | true>();
  for (let i = 0; i < argv.length; i += 1) {
    const token = argv[i] ?? '';
    if (token === '-h') {
      flags.set('help', true);
      continue;
    }
    if (!token.startsWith('--') || token === '--') {
      positional.push(token);
      continue;
    }
    const body = token.slice(2);
    const eq = body.indexOf('=');
    // One value per flag: a second --file would silently replace the first.
    const name = eq === -1 ? body : body.slice(0, eq);
    if (flags.has(name) && name !== 'help')
      throw usage(`--${name} given twice: give it once (bin/pr-reply takes more files after it)`);
    if (eq !== -1) {
      flags.set(body.slice(0, eq), body.slice(eq + 1));
      continue;
    }
    const next = argv[i + 1];
    if (!isBool.has(body) && next !== undefined && !next.startsWith('-')) {
      flags.set(body, next);
      i += 1;
      continue;
    }
    flags.set(body, true);
  }
  return { positional, flags };
}

/** The flag's value; undefined when absent. Present without a value (`--only` last) is exit 64. */
export function flagString(args: Args, name: string): string | undefined {
  const value = args.flags.get(name);
  if (value === true || value === '') throw usage(`--${name} needs a value`);
  return value;
}

export function flagBool(args: Args, name: string): boolean {
  return args.flags.has(name) && args.flags.get(name) !== 'false';
}

/** Refuses (exit 64) any flag outside `known`: a typo must not silently change what runs. */
export function onlyFlags(args: Args, known: readonly string[]): void {
  const allowed = new Set([...known, 'help']);
  for (const name of args.flags.keys()) {
    if (!allowed.has(name))
      throw usage(
        `unknown option --${name}: there is ${[...known.map((k) => `--${k}`), '-h'].join(' ')}`,
      );
  }
}

/** A duration: 90 · 90s · 30m · 1h, in milliseconds; undefined when malformed. */
export function parseDuration(text: string): number | undefined {
  const match = /^(\d+)([smh]?)$/.exec(text);
  if (match === null) return undefined;
  const n = Number(match[1]);
  const unit = match[2] === 'h' ? 3_600_000 : match[2] === 'm' ? 60_000 : 1000;
  return n * unit;
}

/**
 * --repo owner/name: the repo a PR script works on, undefined for lol's own (the bin/ wrappers run
 * from lol's root, so gh would otherwise always find lol). Malformed is exit 64.
 */
export function flagRepo(args: Args): string | undefined {
  const repo = flagString(args, 'repo');
  if (repo !== undefined && !/^[\w.-]+\/[\w.-]+$/.test(repo))
    throw usage(`--repo wants owner/name, not ${repo}`);
  return repo;
}

/** Edit distance between two short strings (insert, delete, substitute, swap neighbours). */
function distance(a: string, b: string): number {
  const d = Array.from({ length: a.length + 1 }, (_, i) =>
    Array.from({ length: b.length + 1 }, (_, j) => (i === 0 ? j : j === 0 ? i : 0)),
  );
  const at = (i: number, j: number): number => d[i]?.[j] ?? 0;
  for (let i = 1; i <= a.length; i += 1)
    for (let j = 1; j <= b.length; j += 1) {
      let best = Math.min(
        at(i - 1, j) + 1,
        at(i, j - 1) + 1,
        at(i - 1, j - 1) + (a[i - 1] === b[j - 1] ? 0 : 1),
      );
      if (i > 1 && j > 1 && a[i - 1] === b[j - 2] && a[i - 2] === b[j - 1])
        best = Math.min(best, at(i - 2, j - 2) + 1);
      const row = d[i];
      if (row !== undefined) row[j] = best;
    }
  return at(a.length, b.length);
}

/**
 * Exit 64 for a `--long` token within two edits of one of `ours` but not equal to it: a script that
 * passes unknown flags on (to ctest) would otherwise run something else than asked.
 */
export function refuseNearMiss(argv: readonly string[], ours: readonly string[]): void {
  for (const token of argv) {
    if (!token.startsWith('--') || ours.includes(token)) continue;
    const near = ours.find((o) => distance(token, o) <= 2);
    if (near !== undefined) throw usage(`unknown option ${token}: did you mean ${near}?`);
  }
}
