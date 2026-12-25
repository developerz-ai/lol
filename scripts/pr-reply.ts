// bin/pr-reply <pr> --file <replies.json|dir> ...: answer review threads in batches (one GraphQL
// mutation per 10 replies, then one to resolve them), the way lol's forge pr_reply tool does, only when
// the replies cover exactly the expected threads. Bodies come from JSON files, never a shell string.
// A bootstrap helper until lol v0.1.0's forge tools replace it.

import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { flagBool, flagRepo, flagString, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, ScriptExit, usage } from './lib/exit';
import { Gh, needGh, type ReplyItem, sameBody } from './lib/gh';
import { printable } from './lib/terminal';

export const HELP = `Usage: bin/pr-reply <pr> --file <replies.json|dir> [<file|dir> ...] [--expect <threads.json|dir>]
                     [--no-resolve] [--repo <owner/name>]

replies: [{ "thread": "<id>", "body": "<markdown>", "resolve": true }, ...]; several files, or a
directory of *.json files (one per agent), are merged
  thread    the thread's GraphQL id (PRRT_…), or the REST id of its first comment (the finding);
            every id must be a thread of <pr>, each thread once, or nothing is posted
  body      the reply: fixed (how) or why not
  resolve   default true; --no-resolve makes every default false

Coverage: nothing is posted unless the replies answer exactly the expected threads: every
expected thread still open has one reply, and no reply names an open thread outside them. Each gap
is listed. A reply to a thread resolved since is left out and named; the others are posted.
  --expect  bin/pr-threads output (--json saved, or its --split directory): the threads the round
            planned; default: the open threads of <pr>, read now. Comments and reviews in it
            ("kind" not "thread") are skipped: bin/pr-reply answers threads.
  --repo    owner/name of the PR's repo (default: lol's own; the bin/ wrapper runs from lol's root)

Posts every reply, 10 per GraphQL mutation, then resolves the posted ones that asked for it (a
thread is never resolved without its answer). A reply whose body is already on its thread is not
posted again, so a re-run after a failure never duplicates one; after a request that failed, the
threads are read back, so a reply GitHub applied anyway counts as posted. GitHub's secondary rate
limit is waited out with backoff (1, 2, 4, 8 min). One line per thread, then a total.

Exit codes: 0 every reply on its thread and every requested resolve done, but for the ones left
            out as resolved since · 1 any not, or a coverage gap (nothing posted) · 64 usage
            · 75 gh or bun is missing`;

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
  options: { expect?: readonly string[]; sleep?: (ms: number) => Promise<void> } = {},
): Promise<number> {
  const sleep = options.sleep;
  // Every id is checked against this PR's own threads before anything is posted: a thread id
  // from another PR, an unknown comment id or the same thread twice stops the whole file.
  const threads = await gh.threads(pr);
  const ids = new Set(threads.map((t) => t.id));
  const byComment = new Map(threads.map((t) => [t.firstComment, t.id]));
  const toThread = (id: string): string | undefined =>
    /^\d+$/.test(id) ? byComment.get(id) : ids.has(id) ? id : undefined;
  const problems: string[] = [];
  const seen = new Set<string>();
  const named: ReplyItem[] = [];
  for (const e of entries) {
    const thread = toThread(e.thread);
    if (thread === undefined)
      problems.push(`${e.thread}: not a review thread (or its first comment) on #${pr}`);
    else if (seen.has(thread)) problems.push(`${e.thread}: thread ${thread} appears twice`);
    else {
      seen.add(thread);
      named.push({ thread, body: e.body, resolve: e.resolve });
    }
  }
  // What GitHub holds is the truth: a body already on its thread is not posted again, and after a
  // failed request (GitHub may have applied it before failing) the threads are read back.
  const onThread = (bodies: Map<string, string[]>, item: ReplyItem): boolean =>
    (bodies.get(item.thread) ?? []).some((body) => sameBody(body, item.body));
  const before = await gh.threadBodies(pr);
  // Coverage: the replies answer exactly the expected threads, or nothing is posted.
  const open = new Set(threads.filter((t) => !t.resolved).map((t) => t.id));
  const expected = new Set<string>();
  for (const id of options.expect ?? [...open]) {
    const thread = toThread(id);
    if (thread === undefined) problems.push(`expected ${id}: not a review thread on #${pr}`);
    else expected.add(thread);
  }
  // A thread no longer open takes no new reply, planned or not: the reviewer closes one itself when
  // it sees the fix. It is left out and named, and the others are answered; a reply meant for an
  // open thread still stops the file, as that one is then without. One resolved with this very
  // reply on it is a re-run's, already done.
  const closed = named.filter((item) => !open.has(item.thread) && !onThread(before, item));
  const items = named.filter((item) => !closed.includes(item));
  for (const item of items) {
    if (open.has(item.thread) && !expected.has(item.thread))
      problems.push(`${item.thread}: not an expected thread of #${pr}`);
  }
  for (const t of threads) {
    if (expected.has(t.id) && open.has(t.id) && !seen.has(t.id))
      problems.push(`${t.id} ${t.path}:${t.line ?? '?'}: open, no reply`);
  }
  if (problems.length > 0) {
    // Ids, paths and GitHub's errors are others' text: never printed with their controls.
    for (const p of problems) write(`error: ${printable(p)}\n`);
    write(`bin/pr-reply: nothing posted: ${problems.length} problem(s); fix the replies\n`);
    return EXIT.red;
  }
  for (const item of closed)
    write(`${printable(`${item.thread}: resolved since, its reply was not posted`)}\n`);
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
  const found = items.filter(
    (item) => posted.get(item.thread)?.posted !== true && onThread(after, item),
  );
  const resolveFailed = await gh.resolveThreads(
    found.filter((item) => item.resolve && open.has(item.thread)).map((item) => item.thread),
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
    write(`${printable(`${item.thread}: ${state}`)}\n`);
  }
  const wanted = items.filter((item) => item.resolve).length;
  write(
    `bin/pr-reply: ${replied} of ${items.length} replied, ${resolved} of ${wanted} resolved on #${pr}\n`,
  );
  return replied === items.length && resolved === wanted ? EXIT.ok : EXIT.red;
}

/** The JSON files a path names: itself, or a directory's *.json (not its subdirectories), sorted. */
export function jsonFiles(path: string): string[] {
  let isDir: boolean;
  try {
    isDir = statSync(path).isDirectory();
  } catch {
    throw red(`bin/pr-reply: cannot read ${path}`);
  }
  if (!isDir) return [path];
  const files = readdirSync(path)
    .filter((f) => f.endsWith('.json'))
    .sort()
    .map((f) => join(path, f));
  if (files.length === 0) throw red(`bin/pr-reply: no *.json in ${path}`);
  return files;
}

const readJson = (file: string): unknown => {
  try {
    return JSON.parse(readFileSync(file, 'utf8'));
  } catch (error) {
    throw usage(`bin/pr-reply: ${file}: not JSON: ${String(error)}`);
  }
};

/** Every file's replies, merged in file order; an error names its file. */
export function readReplies(
  paths: readonly string[],
  resolveDefault: boolean,
): ReturnType<typeof parseReplies> {
  return paths.flatMap(jsonFiles).flatMap((file) => {
    try {
      return parseReplies(readFileSync(file, 'utf8'), resolveDefault);
    } catch (error) {
      if (error instanceof ScriptExit)
        throw new ScriptExit(error.code, `${file}: ${error.message}`);
      throw red(`bin/pr-reply: cannot read ${file}`);
    }
  });
}

/** The thread ids a bin/pr-threads output names: its "thread" entries, comments and reviews skipped. */
export function readExpected(path: string): string[] {
  return jsonFiles(path).flatMap((file) => {
    const doc = readJson(file);
    if (!Array.isArray(doc)) throw usage(`bin/pr-reply: ${file}: --expect wants a JSON array`);
    return doc.flatMap((entry, i) => {
      const e = entry as { thread?: unknown; kind?: unknown };
      if (e.kind !== undefined && e.kind !== 'thread') return [];
      if (typeof e.thread !== 'string' && typeof e.thread !== 'number')
        throw usage(`bin/pr-reply: ${file}: entry ${i} has no "thread"`);
      return [String(e.thread)];
    });
  });
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['no-resolve']);
    onlyFlags(args, ['file', 'no-resolve', 'expect', 'repo']);
    const repo = flagRepo(args);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const pr = Number((args.positional[0] ?? '').replace(/^#/, ''));
    const file = flagString(args, 'file');
    if (args.positional.length < 1 || !Number.isInteger(pr) || pr <= 0 || file === undefined)
      throw usage(HELP);
    needGh('bin/pr-reply');
    const entries = readReplies([file, ...args.positional.slice(1)], !flagBool(args, 'no-resolve'));
    const expect = flagString(args, 'expect');
    return replyPr(
      new Gh(run, join(import.meta.dir, '..'), undefined, repo),
      pr,
      entries,
      (t) => process.stdout.write(t),
      expect === undefined ? {} : { expect: readExpected(expect) },
    );
  });
}
