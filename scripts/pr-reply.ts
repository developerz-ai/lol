// bin/pr-reply <pr> --file replies.json: answer review threads in batches (one GraphQL mutation per
// 20 replies, then one to resolve them), the way lol's forge pr_reply tool does. Bodies come from a
// JSON file, never a shell string. A bootstrap helper until lol v0.1.0's forge tools replace it.

import { join } from 'node:path';
import { flagBool, flagString, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { Gh, type ReplyItem, sameBody } from './lib/gh';

export const HELP = `Usage: bin/pr-reply <pr> --file <replies.json> [--no-resolve]

replies.json: [{ "thread": "<id>", "body": "<markdown>", "resolve": true }, ...]
  thread    the thread's GraphQL id (PRRT_…), or the REST id of its first comment (the finding);
            every id must be a thread of <pr>, each thread once, or nothing is posted
  body      the reply: fixed (how) or why not
  resolve   default true; --no-resolve makes every default false

Posts every reply, 10 per GraphQL mutation, then resolves the posted ones that asked for it (a
thread is never resolved without its answer). A reply whose body is already on its thread is not
posted again, so a re-run after a failure never duplicates one; after a request that failed, the
threads are read back, so a reply GitHub applied anyway counts as posted. GitHub's secondary rate
limit is waited out with backoff (1, 2, 4, 8 min). One line per thread, then a total.

Exit codes: 0 every reply on its thread and every requested resolve done · 1 any not · 64 usage ·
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
  // What GitHub holds is the truth: a body already on its thread is not posted again, and after a
  // failed request (GitHub may have applied it before failing) the threads are read back.
  const onThread = (bodies: Map<string, string[]>, item: ReplyItem): boolean =>
    (bodies.get(item.thread) ?? []).some((body) => sameBody(body, item.body));
  const before = await gh.threadBodies(pr);
  const posted = new Map(
    (
      await gh.replyAll(
        items.filter((item) => !onThread(before, item)),
        sleep,
      )
    ).map((r) => [r.thread, r]),
  );
  const after = [...posted.values()].some((r) => !r.posted) ? await gh.threadBodies(pr) : before;
  // A reply this run did not post, on its thread all the same: before the run, or applied by a
  // request that failed. Resolved here when it asked for it and is not resolved yet.
  const unresolved = new Set(threads.filter((t) => !t.resolved).map((t) => t.id));
  const found = items.filter(
    (item) => posted.get(item.thread)?.posted !== true && onThread(after, item),
  );
  const resolveFailed = await gh.resolveThreads(
    found.filter((item) => item.resolve && unresolved.has(item.thread)).map((item) => item.thread),
    sleep,
  );

  let replied = 0;
  let resolved = 0;
  for (const item of items) {
    const r = posted.get(item.thread);
    let state: string;
    if (r?.posted === true || found.includes(item)) {
      replied += 1;
      const lead = r === undefined ? 'already replied' : 'replied';
      // A posted reply carries its resolve error; a found one has it from the resolve here.
      const why = r?.posted === true ? r.error : resolveFailed.get(item.thread);
      if (!item.resolve) state = lead;
      else if (why === undefined) {
        resolved += 1;
        state = `${lead}, resolved`;
      } else state = `${lead}, not resolved: ${why}`;
    } else state = `error: not on the thread: ${r?.error ?? 'no result'}; a re-run posts it`;
    write(`${item.thread}: ${state}\n`);
  }
  const wanted = items.filter((item) => item.resolve).length;
  write(
    `bin/pr-reply: ${replied} of ${items.length} replied, ${resolved} of ${wanted} resolved on #${pr}\n`,
  );
  return replied === items.length && resolved === wanted ? EXIT.ok : EXIT.red;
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
