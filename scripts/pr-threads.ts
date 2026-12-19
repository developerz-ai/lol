// bin/pr-threads <pr>: what a review round has to answer, one line each, or as JSON, or split by
// owner into one file per agent. The read side of the round bin/pr-reply posts. A bootstrap helper
// until lol's own forge tools (pr_threads, pr_reply) replace it.

import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, refuse, usage } from './lib/exit';
import { Gh } from './lib/gh';
import {
  CONVERSATION,
  type Entry,
  openEntries,
  parseRules,
  type Rule,
  splitEntries,
  UNASSIGNED,
} from './lib/threads';

export const HELP = `Usage: bin/pr-threads <pr> [--json] [--split <rules.json>] [--out <dir>] [--all]
                       [--allow-unassigned] [--repo <owner/name>]

Lists what the round has to answer, one line each: the unresolved review threads
  <id> <path>:<line> <severity> <first line>
and, marked [comment] or [review], each conversation comment and review summary by someone else
that we have not written after (a comment of ours after a comment; any comment, review or thread
reply of ours after a review). A thread whose newest comment is ours ends in "(answered)".
Severity is a finding's bold header ("**critical · bug**", "**major · …**", minor, nit); a 🚫
without one is critical; else "-". Every page of threads, comments and reviews is read (100 a
GraphQL request).
  --json               print [{kind, thread, path, line, severity, title, body, author, is_bot,
                       last_is_ours}] instead (body: the first comment, <!-- --> stripped)
  --split <rules.json> [{"owner": "net", "paths": ["src/lol/net/**", "tests/net_*"]}, ...]:
                       each thread goes to the first rule with a matching glob; writes
                       <out>/<owner>.json for every owner (an empty [] too), <out>/unassigned.json
                       and <out>/conversation.json (the comments and reviews), same shape as --json
  --out <dir>          default tmp/lol/pr-threads/<pr>/ (answers go beside, in <out>/replies/)
  --all                resolved threads and answered comments and reviews too
  --allow-unassigned   a thread no rule matches is not an error
  --repo <owner/name>  the PR's repo (default: lol's own; the bin/ wrapper runs from lol's root)

The round: bin/pr-threads <pr> --split owners.json · each owner writes
<out>/replies/<owner>.json · bin/pr-reply <pr> --file <out>/replies --expect <out> · push.

Exit codes: 0 listed · 1 a thread no rule matches (without --allow-unassigned) or a gh call
failed · 64 bad usage · 75 gh or bun is missing`;

const where = (e: Entry): string =>
  e.kind === 'thread' ? `${e.path}:${e.line ?? '?'}` : `[${e.kind}] @${e.author}`;

const lineOf = (e: Entry): string => {
  const text = e.title.length > 140 ? `${e.title.slice(0, 139)}…` : e.title;
  return `${e.thread} ${where(e)} ${e.severity} ${text}${e.kind === 'thread' && e.last_is_ours ? ' (answered)' : ''}\n`;
};

/** "3 critical, 5 major, 2 -": the severities present, worst first. */
export function severityCounts(entries: readonly Entry[]): string {
  const order = ['critical', 'major', 'minor', 'nit', '-'];
  return order
    .map((s) => [s, entries.filter((e) => e.severity === s).length] as const)
    .filter(([, n]) => n > 0)
    .map(([s, n]) => `${n} ${s}`)
    .join(', ');
}

export interface Options {
  readonly json: boolean;
  readonly all: boolean;
  readonly rules?: readonly Rule[];
  readonly out: string;
  readonly allowUnassigned: boolean;
}

export async function listThreads(
  gh: Gh,
  pr: number,
  o: Options,
  write: (text: string) => void,
): Promise<number> {
  const me = await gh.viewer();
  const entries = openEntries(await gh.reviewItems(pr), me, o.all);
  const threads = entries.filter((e) => e.kind === 'thread');
  const others = entries.length - threads.length;
  const counts = severityCounts(threads);
  const tally = `${threads.length} ${o.all ? '' : 'open '}thread(s)${counts === '' ? '' : ` (${counts})`}, ${others} comment(s) and review(s) to answer on #${pr}`;
  if (o.rules === undefined) {
    if (o.json) write(`${JSON.stringify(entries, null, 2)}\n`);
    else {
      for (const e of entries) write(lineOf(e));
      write(`bin/pr-threads: ${tally}\n`);
    }
    return EXIT.ok;
  }
  mkdirSync(o.out, { recursive: true });
  const split = splitEntries(entries, o.rules);
  for (const [owner, list] of split) {
    writeFileSync(join(o.out, `${owner}.json`), `${JSON.stringify(list, null, 2)}\n`);
    if (owner !== UNASSIGNED && owner !== CONVERSATION && list.length > 0)
      write(`${owner}: ${list.length} (${severityCounts(list)})\n`);
  }
  const conversation = split.get(CONVERSATION) ?? [];
  for (const e of conversation) write(lineOf(e));
  const unassigned = split.get(UNASSIGNED) ?? [];
  for (const e of unassigned)
    write(`${o.allowUnassigned ? '' : 'error: '}unassigned: ${lineOf(e)}`);
  write(`bin/pr-threads: ${tally}; ${unassigned.length} unassigned; files in ${o.out}\n`);
  return unassigned.length > 0 && !o.allowUnassigned ? EXIT.red : EXIT.ok;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['json', 'all', 'allow-unassigned']);
    onlyFlags(args, ['json', 'all', 'allow-unassigned', 'split', 'out', 'repo']);
    const repo = flagRepo(args);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const pr = Number((args.positional[0] ?? '').replace(/^#/, ''));
    if (args.positional.length !== 1 || !Number.isInteger(pr) || pr <= 0) throw usage(HELP);
    const rulesFile = flagString(args, 'split');
    if (rulesFile !== undefined && flagBool(args, 'json'))
      throw usage('bin/pr-threads: --json prints; --split writes files: pick one');
    if (Bun.which('gh') === null)
      throw refuse('bin/pr-threads: gh not found: install the GitHub CLI');
    const root = join(import.meta.dir, '..');
    let rules: Rule[] | undefined;
    if (rulesFile !== undefined) {
      const text = await Bun.file(rulesFile)
        .text()
        .catch(() => {
          throw red(`bin/pr-threads: cannot read ${rulesFile}`);
        });
      rules = parseRules(text);
    }
    return listThreads(
      new Gh(run, root, undefined, repo),
      pr,
      {
        json: flagBool(args, 'json'),
        all: flagBool(args, 'all'),
        ...(rules === undefined ? {} : { rules }),
        out: flagString(args, 'out') ?? join(root, 'tmp/lol/pr-threads', String(pr)),
        allowUnassigned: flagBool(args, 'allow-unassigned'),
      },
      (t) => process.stdout.write(t),
    );
  });
}
