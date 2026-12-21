// bin/pr-resolve <pr> [--list]: resolve every unresolved review thread whose newest comment is
// your reply (one GraphQL resolveReviewThread each); --list only shows the unresolved ones. A small bootstrap
// helper: once v0.1.0 ships, lol's pr_threads / pr_reply tools replace it.

import { join } from 'node:path';
import { flagBool, flagRepo, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { Gh, needGh } from './lib/gh';
import { printable } from './lib/terminal';

export const HELP = `Usage: bin/pr-resolve <pr> [--list] [--repo <owner/name>]

Resolves every unresolved review thread on the PR whose newest comment is yours (the gh login),
10 threads per GraphQL mutation (smaller when GitHub refuses the size) with backoff on GitHub's secondary rate limit:
answer a finding (fixed, or why not) first, then run this. A thread nobody answered, or where the
reviewer wrote after your reply, stays open.
  --list   only print the unresolved threads: id, path:line, replies
  --repo   owner/name of the PR's repo (default: lol's own; the bin/ wrapper runs from lol's root)

Exit codes: 0 no unresolved thread left · 1 some are still open (unanswered) or a call failed ·
            64 bad usage · 75 gh or bun is missing`;

export async function resolvePr(
  gh: Gh,
  pr: number,
  list: boolean,
  write: (text: string) => void,
): Promise<number> {
  const open = (await gh.threads(pr)).filter((t) => !t.resolved);
  const where = (t: { path: string; line: number | null }): string =>
    printable(`${t.path}:${t.line ?? '?'}`);
  if (list) {
    for (const t of open) write(`${t.id} ${where(t)} replies=${t.comments - 1}\n`);
    write(`bin/pr-resolve: ${open.length} unresolved thread(s) on #${pr}\n`);
    return open.length === 0 ? EXIT.ok : EXIT.red;
  }
  // Answered = the last word is ours: a reviewer's follow-up reopens the question.
  const me = await gh.viewer();
  const waiting: string[] = [];
  const answered = open.filter((t) => {
    const ok = t.comments >= 2 && t.lastAuthor === me;
    if (!ok) waiting.push(where(t));
    return ok;
  });
  // One mutation per 10 threads, not one request each (GitHub's secondary rate limit).
  const failed = await gh.resolveThreads(answered.map((t) => t.id));
  let resolved = 0;
  for (const t of answered) {
    const why = failed.get(t.id);
    if (why === undefined) {
      resolved += 1;
      write(`resolved ${where(t)}\n`);
    } else waiting.push(`${where(t)} (resolve failed: ${why})`);
  }
  for (const w of waiting) write(`open, not answered by ${me}: ${w}\n`);
  write(`bin/pr-resolve: resolved ${resolved}, ${waiting.length} still open on #${pr}\n`);
  return waiting.length === 0 ? EXIT.ok : EXIT.red;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['list']);
    onlyFlags(args, ['list', 'repo']);
    const repo = flagRepo(args);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const pr = Number((args.positional[0] ?? '').replace(/^#/, ''));
    if (args.positional.length !== 1 || !Number.isInteger(pr) || pr <= 0) throw usage(HELP);
    needGh('bin/pr-resolve');
    return resolvePr(
      new Gh(run, join(import.meta.dir, '..'), undefined, repo),
      pr,
      flagBool(args, 'list'),
      (t) => process.stdout.write(t),
    );
  });
}
