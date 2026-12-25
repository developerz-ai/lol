// bun scripts/web-gate.ts: web/'s own gate (`x verify`), for bin/check's web stage and CI's web
// verdict. It keeps the JSON document of the run and prints what it says for a reader.

import { mkdirSync, readdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { EXIT, main, refuse, usage } from './lib/exit';
import { lastJson, parseWebPart, verdictLines, verifyArgs } from './lib/web';

export const HELP = `Usage: bun scripts/web-gate.ts [--part "<step>[,<step>...][ k/n]"] [--out <file>]
       bun scripts/web-gate.ts --merge <dir>

Runs \`x verify\` in web/: the whole gate, or with --part some of its steps (k/n: one slice of their
test files). --out keeps the run's JSON document, red or green. --merge folds the documents in <dir>
(*.json, in directories of it too, one per part) into the one verdict: green only when together they were the whole gate.
Prints the red steps' output and their findings, one \`error:\` line each; progress goes to stderr.
bin/check --only web is how to run it: that brings its packages and its Postgres up first.

Exit codes: 0 green · 64 bad usage · 75 web/ has no packages installed · other: red`;

/** What an install puts there: without it `x` would be some other program, or none. */
const X = 'node_modules/.bin/x';

/** Runs web/'s own `verify` script; its stdout is kept. */
export type Verify = (args: readonly string[]) => Promise<{ code: number; stdout: string }>;

/** Its stderr goes on as it comes: the log of a run that hangs names the step it hangs in. */
const verifyIn =
  (web: string): Verify =>
  async (args) => {
    const child = Bun.spawn(['bun', 'run', '--silent', 'verify', ...args], {
      cwd: web,
      stdio: ['ignore', 'pipe', 'inherit'],
    });
    const stdout = await new Response(child.stdout).text();
    return { code: await child.exited, stdout };
  };

/** The exit code of one run, its document written to `out` and told to `write`. */
export async function grade(
  verify: Verify,
  args: readonly string[],
  out: string | undefined,
  write: (text: string) => void,
): Promise<number> {
  const { code, stdout } = await verify([...args, '--json']);
  const doc = lastJson(stdout);
  if (out !== undefined && doc !== undefined) {
    mkdirSync(dirname(out), { recursive: true });
    writeFileSync(out, `${JSON.stringify(doc)}\n`);
  }
  const lines = verdictLines(doc);
  if (lines === undefined) {
    write(`${stdout}\nweb: error: x verify ended with ${code} and no document\n`);
    return code === 0 ? EXIT.red : code;
  }
  write(`${lines.join('\n')}\n`);
  // The document and the exit code must agree: one of them red is red.
  if (code !== 0) return code;
  return doc?.['ok'] === true ? EXIT.ok : EXIT.red;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, ['part', 'out', 'merge']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (args.positional.length > 0) throw usage(`web-gate: unexpected ${args.positional[0]}`);
    const web = join(import.meta.dir, '..', 'web');
    if (!(await Bun.file(join(web, X)).exists()))
      throw refuse('web-gate: web/ has no packages installed: (cd web && bun install)');
    const verify = verifyIn(web);
    const write = (text: string): void => void process.stdout.write(text);
    const merge = flagString(args, 'merge');
    if (merge !== undefined) {
      const dir = resolve(merge);
      const parts = readdirSync(dir, { recursive: true, encoding: 'utf8' }).filter((f) =>
        f.endsWith('.json'),
      );
      return grade(verify, ['merge', ...parts.sort().map((f) => join(dir, f))], undefined, write);
    }
    const text = flagString(args, 'part');
    const part = text === undefined ? undefined : parseWebPart(text);
    if (text !== undefined && part === undefined) throw usage(`web-gate: bad --part ${text}`);
    const out = flagString(args, 'out');
    return grade(verify, verifyArgs(part), out && resolve(out), write);
  });
}
