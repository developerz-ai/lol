// bin/pr-reply <pr> --file replies.json: answer review threads in batches (one GraphQL mutation per
// 20 replies, then one to resolve them), the way lol's forge pr_reply tool does. Bodies come from a
// JSON file, never a shell string. A bootstrap helper until lol v0.1.0's forge tools replace it.

import { join } from 'node:path';
import { flagBool, flagString, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { Gh, type ReplyItem } from './lib/gh';

export const HELP = `Usage: bin/pr-reply <pr> --file <replies.json> [--no-resolve]

replies.json: [{ "thread": "<id>", "body": "<markdown>", "resolve": true }, ...]
  thread    the thread's GraphQL id (PRRT_…), or the REST id of its first comment (the finding);
            every id must be a thread of <pr>, each thread once, or nothing is posted
  body      the reply: fixed (how) or why not
  resolve   default true; --no-resolve makes every default false

Posts every reply, 10 per GraphQL mutation, then resolves the posted ones that asked for it (a
thread is never resolved without its answer). GitHub's secondary rate limit is waited out with
backoff (1, 2, 4, 8 min). One line per thread, then a total.

Exit codes: 0 every reply posted and every requested resolve done · 1 any failed · 64 usage ·
            75 gh or bun is missing`;

/** The file's entries, checked; numeric thread ids stay strings for the lookup. */
export function parseReplies(
  text: string,
  resolveDefault: boolean,
): { thread: string; body: string; resolve: boolean }[] {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch (error) {
    throw usage(`bin/pr-reply: the replies file is not JSON: ${String(error)}`);
  }
  if (!Array.isArray(doc)) throw usage('bin/pr-reply: the replies file must be a JSON array');
  return doc.map((entry, i) => {
    const e = entry as { thread?: unknown; body?: unknown; resolve?: unknown };
    const thread = typeof e.thread === 'number' ? String(e.thread) : e.thread;
    if (
      typeof thread !== 'string' ||
      thread === '' ||
      typeof e.body !== 'string' ||
      e.body.trim() === ''
    )
      throw usage(`bin/pr-reply: entry ${i} needs a "thread" and a non-empty "body"`);
    if (e.resolve !== undefined && typeof e.resolve !== 'boolean')
      throw usage(`bin/pr-reply: entry ${i}: "resolve" must be true or false`);
    return { thread, body: e.body, resolve: e.resolve ?? resolveDefault };
  });
}

export async function replyPr(
  gh: Gh,
  pr: number,
  entries: readonly { thread: string; body: string; resolve: boolean }[],
  write: (text: string) => void,
  sleep?: (ms: number) => Promise<void>,
): Promise<number> {
  // Every id is checked against this PR's own threads before anything is posted: a thread id
  // from another PR, an unknown comment id or the same thread twice stops the whole file.
  const threads = await gh.threads(pr);
  const ids = new Set(threads.map((t) => t.id));
  const byComment = new Map(threads.map((t) => [t.firstComment, t.id]));
  const problems: string[] = [];
  const seen = new Set<string>();
  const items: ReplyItem[] = [];
  for (const e of entries) {
    const thread = /^\d+$/.test(e.thread)
      ? byComment.get(e.thread)
      : ids.has(e.thread)
        ? e.thread
        : undefined;
    if (thread === undefined)
      problems.push(`${e.thread}: not a review thread (or its first comment) on #${pr}`);
    else if (seen.has(thread)) problems.push(`${e.thread}: thread ${thread} appears twice`);
    else {
      seen.add(thread);
      items.push({ thread, body: e.body, resolve: e.resolve });
    }
  }
  if (problems.length > 0) {
    for (const p of problems) write(`error: ${p}\n`);
    write('bin/pr-reply: nothing posted; fix the file\n');
    return EXIT.red;
  }
  let failed = 0;
  for (const r of await gh.replyAll(items, sleep)) {
    const state =
      r.error !== undefined ? `error: ${r.error}` : r.resolved ? 'replied, resolved' : 'replied';
    if (r.error !== undefined) failed += 1;
    write(`${r.thread}: ${state}\n`);
  }
  write(`bin/pr-reply: ${entries.length - failed} of ${entries.length} done on #${pr}\n`);
  return failed === 0 ? EXIT.ok : EXIT.red;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['no-resolve']);
    onlyFlags(args, ['file', 'no-resolve']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const pr = Number((args.positional[0] ?? '').replace(/^#/, ''));
    const file = flagString(args, 'file');
    if (args.positional.length !== 1 || !Number.isInteger(pr) || pr <= 0 || file === undefined)
      throw usage(HELP);
    const text = await Bun.file(file)
      .text()
      .catch(() => {
        throw red(`bin/pr-reply: cannot read ${file}`);
      });
    const entries = parseReplies(text, !flagBool(args, 'no-resolve'));
    return replyPr(new Gh(run, join(import.meta.dir, '..')), pr, entries, (t) =>
      process.stdout.write(t),
    );
  });
}
