// GitHub through the `gh` CLI (its login; no token handling here), through a Runner so tests use
// a fake. Each read is one call; a failed call ends the script naming the command, never reads as
// "nothing there".

import { existsSync } from 'node:fs';
import type { Runner, RunOptions, RunResult } from './exec';
import { EXIT, refuse, ScriptExit } from './exit';
import { patient } from './quota';

export interface PrView {
  readonly number: number;
  readonly url: string;
  readonly head: string;
  readonly headRef: string;
  /** The branch it merges into. */
  readonly base: string;
  /** OPEN · CLOSED · MERGED */
  readonly state: string;
  /** MERGEABLE · CONFLICTING · UNKNOWN */
  readonly mergeable: string;
}

export interface Check {
  readonly name: string;
  /** pass · fail · pending · skipping · cancel */
  readonly bucket: string;
  readonly link: string;
}

export interface Thread {
  readonly id: string;
  readonly path: string;
  readonly line: number | null;
  /** Comments on the thread: more than one means someone replied to the finding. */
  readonly comments: number;
  /** Who wrote the newest comment: a reviewer's follow-up means the thread is not answered. */
  readonly lastAuthor: string;
  /** The REST id of the finding (the thread's first comment), as review tooling quotes it; a
   * string: the ids outgrow GraphQL's 32-bit Int. */
  readonly firstComment: string;
}

export interface ReplyItem {
  /** The thread's GraphQL id (PRRT_…). */
  readonly thread: string;
  readonly body: string;
  /** Resolve it once the reply is posted. */
  readonly resolve: boolean;
}

export interface ReplyResult {
  readonly thread: string;
  readonly posted: boolean;
  readonly resolved: boolean;
  readonly error?: string;
}

/**
 * Threads per mutation. GitHub caps the work one request may do ("Resource limits for this query
 * exceeded" on the aliases past it, about a dozen mutations); what it refuses goes again in a
 * smaller batch.
 */
export const BATCH = 10;
const RESOURCE_LIMIT = /resource limits for this query exceeded/i;

/** Waits between attempts after GitHub's secondary (abuse) rate limit answers, in ms. */
export const BACKOFF_MS = [60_000, 120_000, 240_000, 480_000];

export interface FailedJob {
  readonly run: string;
  readonly job: string;
  readonly name: string;
  /** Steps the job recorded: zero means it never ran (an infrastructure failure). */
  readonly steps: number;
}

const THREADS_QUERY = `query($owner:String!,$name:String!,$pr:Int!,$endCursor:String){
  repository(owner:$owner,name:$name){pullRequest(number:$pr){
    reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}
      nodes{id isResolved path line comments(last:1){totalCount nodes{author{login}}}
        opening:comments(first:1){nodes{fullDatabaseId}}}}}}}`;

const BODIES_QUERY = `query($owner:String!,$name:String!,$pr:Int!,$endCursor:String){
  repository(owner:$owner,name:$name){pullRequest(number:$pr){
    reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}
      nodes{id comments(last:100){nodes{body}}}}}}}`;

// For bin/pr-threads: a thread's finding is its first comment, its state the newest comment's
// author; neither needs the comments paged (first:1 and last:1 are exact at any length).
const ITEM_THREADS_QUERY = `query($owner:String!,$name:String!,$pr:Int!,$endCursor:String){
  repository(owner:$owner,name:$name){pullRequest(number:$pr){
    reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}
      nodes{id isResolved path line
        opening:comments(first:1){nodes{body createdAt author{login __typename}}}
        newest:comments(last:1){nodes{author{login}}}}}}}}`;

const ITEM_COMMENTS_QUERY = `query($owner:String!,$name:String!,$pr:Int!,$endCursor:String){
  repository(owner:$owner,name:$name){pullRequest(number:$pr){
    comments(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}
      nodes{id body updatedAt author{login __typename}}}}}}`;

const ITEM_REVIEWS_QUERY = `query($owner:String!,$name:String!,$pr:Int!,$endCursor:String){
  repository(owner:$owner,name:$name){pullRequest(number:$pr){
    reviews(first:100,after:$endCursor){pageInfo{hasNextPage endCursor}
      nodes{id body submittedAt updatedAt author{login __typename}}}}}}`;

/** A review thread, a conversation comment or a review, as GitHub holds it. */
export interface RawItem {
  readonly kind: 'thread' | 'comment' | 'review';
  /** PRRT_… · IC_… · PRR_… */
  readonly id: string;
  readonly path: string;
  readonly line: number | null;
  readonly resolved: boolean;
  /** The thread's first comment; the comment's or the review's body. */
  readonly body: string;
  readonly author: string;
  readonly isBot: boolean;
  /** Who wrote the newest comment of a thread; the author for a comment or a review. */
  readonly lastAuthor: string;
  /** ISO time: a thread's finding was written, a comment or review last edited. */
  readonly at: string;
}

export interface RunInfo {
  readonly id: string;
  /** The workflow's id: two workflow files may share a display name. */
  readonly workflowId: string;
  /** The workflow's name (ci, release, …), for display. */
  readonly workflow: string;
  /** Its file, .github/workflows/ci.yml. */
  readonly path: string;
  /** The run's attempt: a re-run keeps the id and counts up. */
  readonly attempt: number;
  /** queued · in_progress · completed */
  readonly status: string;
  /** '' until it completes */
  readonly conclusion: string;
}

/** A run, with what started it and on what. */
export interface RunRow extends RunInfo {
  /** pull_request · push · schedule · workflow_run · … */
  readonly event: string;
  readonly branch: string;
  readonly head: string;
  /** ISO time it was created. */
  readonly at: string;
  /** ISO time its newest attempt began: `at`, or when somebody ran it again. */
  readonly startedAt: string;
}

const RUN_FIELDS =
  'id: (.id | tostring), workflowId: (.workflow_id | tostring), workflow: .name, path: (.path // ""), attempt: (.run_attempt // 1), status, conclusion: (.conclusion // "")';
const RUN_JQ = `{${RUN_FIELDS}} | @json`;
const RUN_ROW_JQ = `{${RUN_FIELDS}, event, branch: (.head_branch // ""), head: .head_sha, at: .created_at, startedAt: (.run_started_at // .created_at)} | @json`;

export interface Commit {
  readonly sha: string;
  /** The first line of its message. */
  readonly title: string;
  /** ISO time it was committed. */
  readonly at: string;
}

export interface JobInfo {
  readonly id: string;
  readonly name: string;
  readonly status: string;
  /** failure · cancelled · timed_out · success · skipped · '' while it runs */
  readonly conclusion: string;
  /** Its steps that neither succeeded nor were skipped: failure, cancelled, still running. */
  readonly steps: readonly { readonly name: string; readonly conclusion: string }[];
}

/** `--jq '… | @json'` output: one JSON value a line. */
const jsonLines = <T>(out: string): T[] =>
  out
    .split('\n')
    .filter((l) => l.trim() !== '')
    .map((l) => JSON.parse(l) as T);

/** A comment body as compared for "already posted": GitHub may store CRLF and trim the ends. */
export const sameBody = (a: string, b: string): boolean =>
  a.replace(/\r\n/g, '\n').trim() === b.replace(/\r\n/g, '\n').trim();

/** One mutation answering many threads, an alias each (r0, r1, …): one request, not one each. */
export function replyMutation(items: readonly ReplyItem[]): {
  query: string;
  variables: Record<string, string>;
} {
  const params: string[] = [];
  const fields: string[] = [];
  const variables: Record<string, string> = {};
  items.forEach((item, i) => {
    params.push(`$t${i}:ID!`, `$b${i}:String!`);
    fields.push(
      `r${i}:addPullRequestReviewThreadReply(input:{pullRequestReviewThreadId:$t${i},body:$b${i}}){comment{id}}`,
    );
    variables[`t${i}`] = item.thread;
    variables[`b${i}`] = item.body;
  });
  return { query: `mutation(${params.join(',')}){${fields.join(' ')}}`, variables };
}

/** One mutation resolving many threads, an alias each (s0, s1, …). */
export function resolveMutation(threads: readonly string[]): {
  query: string;
  variables: Record<string, string>;
} {
  const params: string[] = [];
  const fields: string[] = [];
  const variables: Record<string, string> = {};
  threads.forEach((id, i) => {
    params.push(`$t${i}:ID!`);
    fields.push(`s${i}:resolveReviewThread(input:{threadId:$t${i}}){thread{isResolved}}`);
    variables[`t${i}`] = id;
  });
  return { query: `mutation(${params.join(',')}){${fields.join(' ')}}`, variables };
}

interface GraphqlResponse {
  readonly data?: Record<string, unknown> | null;
  readonly errors?: readonly { message: string; path?: readonly (string | number)[] }[];
}

/** alias → its first error message. */
const errorsByAlias = (r: GraphqlResponse): Map<string, string> => {
  const out = new Map<string, string>();
  for (const e of r.errors ?? []) {
    const alias = String(e.path?.[0] ?? '');
    if (!out.has(alias)) out.set(alias, e.message);
  }
  return out;
};

const SECONDARY_LIMIT = /secondary rate limit|abuse|HTTP 403|was submitted too quickly/i;

/** Refuse (75) without the gh CLI: every GitHub read and write of the scripts goes through it. */
export function needGh(script: string, which: (name: string) => string | null = Bun.which): void {
  if (which('gh') === null)
    throw refuse(
      `${script}: gh not found: install the GitHub CLI (https://cli.github.com), then gh auth login`,
    );
}

/**
 * A gh command aimed at `repo` (owner/name) instead of the repo gh finds from its cwd: the
 * `{owner}/{repo}` of an api path filled in, `--repo` added to pr, run and issue commands. Unchanged
 * when repo is undefined.
 */
export function withRepo(args: readonly string[], repo: string | undefined): string[] {
  if (repo === undefined) return [...args];
  const out = args.map((a) => a.replaceAll('{owner}/{repo}', repo));
  return ['pr', 'run', 'issue'].includes(args[0] ?? '') ? [...out, '--repo', repo] : out;
}

/** The run and job ids in an Actions job URL. */
export function actionsJob(link: string): { run: string; job: string } | undefined {
  const match = /\/actions\/runs\/(\d+)\/job\/(\d+)/.exec(link);
  return match === null ? undefined : { run: match[1] ?? '', job: match[2] ?? '' };
}

export class Gh {
  /**
   * `left` bounds every call: the milliseconds the caller still has, or undefined for no limit.
   * A call past it ends the script with exit 2 (timed out), never a hang. A call GitHub refuses
   * because the hourly quota is gone waits for the refill (quota.ts).
   */
  constructor(
    run: Runner,
    private readonly cwd: string = process.cwd(),
    private readonly left: () => number | undefined = () => undefined,
    /** owner/name: every call goes to this repo; undefined = the repo of `cwd` (lol's own). */
    private readonly repo?: string,
  ) {
    this.run = patient(run, { left });
  }

  private readonly run: Runner;

  private async exec(args: readonly string[], extra: RunOptions = {}): Promise<RunResult> {
    const ms = this.left();
    if (ms !== undefined && ms <= 0)
      throw new ScriptExit(EXIT.timeout, `gh ${args.slice(0, 2).join(' ')}: timed out`);
    const result = await this.run(['gh', ...withRepo(args, this.repo)], {
      cwd: this.cwd,
      ...extra,
      ...(ms === undefined ? {} : { timeoutMs: ms }),
    });
    if (result.timedOut)
      throw new ScriptExit(EXIT.timeout, `gh ${args.slice(0, 3).join(' ')} timed out`);
    return result;
  }

  private async call(args: readonly string[], extra: RunOptions = {}): Promise<string> {
    const result = await this.exec(args, extra);
    if (result.code !== 0) {
      const why = result.stderr
        .split('\n')
        .find((l) => l.trim() !== '' && !l.startsWith('hint:') && !l.startsWith('  '));
      throw new ScriptExit(
        1,
        `gh ${args.slice(0, 3).join(' ')} failed (${result.code}): ${why ?? ''}`.trim(),
      );
    }
    return result.stdout;
  }

  private async json<T>(args: readonly string[]): Promise<T> {
    return JSON.parse(await this.call(args)) as T;
  }

  async prView(pr: number): Promise<PrView> {
    const v = await this.json<{
      number: number;
      url: string;
      headRefOid: string;
      headRefName: string;
      baseRefName: string;
      state: string;
      mergeable: string;
    }>([
      'pr',
      'view',
      String(pr),
      '--json',
      'number,url,headRefOid,headRefName,baseRefName,state,mergeable',
    ]);
    return {
      number: v.number,
      url: v.url,
      head: v.headRefOid,
      headRef: v.headRefName,
      base: v.baseRefName,
      state: v.state,
      mergeable: v.mergeable,
    };
  }

  /** Commits on `base`, read now, that `head` lacks: 0 = the head is built on the base's tip. */
  async behindBy(base: string, head: string): Promise<number> {
    const out = await this.call([
      'api',
      `repos/{owner}/{repo}/compare/${encodeURIComponent(base)}...${head}`,
      '--jq',
      '.behind_by',
    ]);
    const n = Number(out.trim());
    if (out.trim() === '' || !Number.isInteger(n) || n < 0)
      throw new ScriptExit(EXIT.red, `gh api compare: no behind_by in ${JSON.stringify(out)}`);
    return n;
  }

  /** Merges the base branch into the PR's branch on GitHub: a new head, so CI runs again. */
  async updateBranch(url: string): Promise<void> {
    await this.call(['pr', 'update-branch', url]);
  }

  /** Squash-merges exactly `head`: a push since makes GitHub refuse instead of land. */
  async merge(url: string, head: string): Promise<void> {
    await this.call([
      'pr',
      'merge',
      url,
      '--squash',
      '--delete-branch',
      '--match-head-commit',
      head,
    ]);
  }

  /** The PR's state after a merge, and its merge commit ('' while there is none). */
  async merged(pr: number): Promise<{ state: string; sha: string }> {
    const v = await this.json<{ state: string; mergeCommit: { oid: string } | null }>([
      'pr',
      'view',
      String(pr),
      '--json',
      'state,mergeCommit',
    ]);
    return { state: v.state, sha: v.mergeCommit?.oid ?? '' };
  }

  /** The checks on the PR's head; [] while none has registered. gh exits 8 while any is pending. */
  async checks(pr: number): Promise<Check[]> {
    const result = await this.exec(['pr', 'checks', String(pr), '--json', 'name,bucket,link']);
    if (
      result.code === 0 ||
      result.code === 8 ||
      (result.code === 1 && result.stdout.trim().startsWith('['))
    ) {
      return JSON.parse(result.stdout) as Check[];
    }
    if (/no checks reported/.test(result.stderr)) return [];
    throw new ScriptExit(1, `gh pr checks ${pr} failed (${result.code}): ${result.stderr.trim()}`);
  }

  /** The newest review of `login` that passes `keep`: its body and GitHub's state for it. */
  async latestReview(
    pr: number,
    login: string,
    keep: (body: string) => boolean,
  ): Promise<{ body: string; state: string } | undefined> {
    // Every page (oldest first): the newest review can be past the first hundred.
    const out = await this.call([
      'api',
      '--paginate',
      `repos/{owner}/{repo}/pulls/${pr}/reviews?per_page=100`,
      '--jq',
      '.[] | {login: (.user.login // ""), body, state: (.state // "")} | @json',
    ]);
    let newest: { body: string; state: string } | undefined;
    for (const text of out.split('\n')) {
      if (text.trim() === '') continue;
      const r = JSON.parse(text) as { login: string; body: string; state?: string };
      // The exact account: a look-alike login must never pass for the reviewer.
      if (r.login === login && keep(r.body)) newest = { body: r.body, state: r.state ?? '' };
    }
    return newest;
  }

  /** One paginated query over the PR's review threads: the `--jq` output, a JSON line each. */
  private threadPages(pr: number, query: string, jq: string): Promise<string> {
    return this.prPages(pr, query, 'reviewThreads', jq);
  }

  /**
   * One paginated query over a connection of the PR (reviewThreads, comments, reviews): gh pages
   * it by $endCursor, 100 nodes a request; the `--jq` output, a JSON line per node.
   */
  /** owner/name of the repo every call goes to: --repo's, else the one gh finds from cwd. */
  async repoName(): Promise<string> {
    this.named ??=
      this.repo ??
      (await this.call(['repo', 'view', '--json', 'nameWithOwner', '-q', '.nameWithOwner'])).trim();
    return this.named;
  }

  private named: string | undefined;

  private async prPages(
    pr: number,
    query: string,
    connection: string,
    jq: string,
  ): Promise<string> {
    const [owner, name] = (await this.repoName()).split('/');
    return this.call([
      'api',
      'graphql',
      '--paginate',
      '-F',
      `owner=${owner ?? ''}`,
      '-F',
      `name=${name ?? ''}`,
      '-F',
      `pr=${pr}`,
      '-f',
      `query=${query}`,
      '--jq',
      `.data.repository.pullRequest.${connection}.nodes[] | ${jq} | @json`,
    ]);
  }

  /** Every review thread, all pages (GraphQL, 100 per page). */
  async threads(pr: number): Promise<(Thread & { resolved: boolean })[]> {
    const out = await this.threadPages(
      pr,
      THREADS_QUERY,
      '{id, isResolved, path, line, comments: .comments.totalCount, lastAuthor: (.comments.nodes[0].author.login // ""), firstComment: (.opening.nodes[0].fullDatabaseId // "")}',
    );
    const seen = new Set<string>();
    const threads: (Thread & { resolved: boolean })[] = [];
    for (const text of out.split('\n')) {
      if (text.trim() === '') continue;
      const t = JSON.parse(text) as {
        id: string;
        isResolved: boolean;
        path: string;
        line: number | null;
        comments: number;
        lastAuthor: string;
        firstComment: string;
      };
      if (seen.has(t.id)) continue;
      seen.add(t.id);
      threads.push({
        id: t.id,
        path: t.path,
        line: t.line,
        comments: t.comments,
        lastAuthor: t.lastAuthor,
        firstComment: t.firstComment,
        resolved: t.isResolved,
      });
    }
    return threads;
  }

  /** The bodies of each review thread's comments (its newest 100), by thread id. */
  async threadBodies(pr: number): Promise<Map<string, string[]>> {
    const out = await this.threadPages(pr, BODIES_QUERY, '{id, bodies: [.comments.nodes[].body]}');
    const bodies = new Map<string, string[]>();
    for (const text of out.split('\n')) {
      if (text.trim() === '') continue;
      const t = JSON.parse(text) as { id: string; bodies: string[] };
      if (!bodies.has(t.id)) bodies.set(t.id, t.bodies); // pages can repeat a thread
    }
    return bodies;
  }

  /**
   * Everything a reviewer said on the PR, all pages: each review thread (its finding: the first
   * comment, and who wrote the newest), each conversation comment and each review with a body.
   * A page repeating a node is read once. Without `all`, a resolved thread is dropped by gh's jq
   * on each page: its body is never read into memory.
   */
  async reviewItems(pr: number, all = true): Promise<RawItem[]> {
    const parse = async (
      kind: RawItem['kind'],
      query: string,
      connection: string,
      jq: string,
    ): Promise<RawItem[]> => {
      const out = await this.prPages(pr, query, connection, jq);
      const seen = new Set<string>();
      const items: RawItem[] = [];
      for (const text of out.split('\n')) {
        if (text.trim() === '') continue;
        const r = JSON.parse(text) as Omit<RawItem, 'kind'>;
        if (seen.has(r.id)) continue;
        seen.add(r.id);
        items.push({ ...r, kind });
      }
      return items;
    };
    const who = (node: string) =>
      `author: (${node}.author.login // ""), isBot: (${node}.author.__typename == "Bot")`;
    return [
      ...(await parse(
        'thread',
        ITEM_THREADS_QUERY,
        'reviewThreads',
        `select(${all} or (.isResolved | not)) | {id, path, line, resolved: .isResolved, body: (.opening.nodes[0].body // ""), ${who('.opening.nodes[0]')}, lastAuthor: (.newest.nodes[0].author.login // ""), at: (.opening.nodes[0].createdAt // "")}`,
      )),
      ...(await parse(
        'comment',
        ITEM_COMMENTS_QUERY,
        'comments',
        `{id, path: "", line: null, resolved: false, body, ${who('')}, lastAuthor: (.author.login // ""), at: .updatedAt}`,
      )),
      ...(await parse(
        'review',
        ITEM_REVIEWS_QUERY,
        'reviews',
        `{id, path: "", line: null, resolved: false, body, ${who('')}, lastAuthor: (.author.login // ""), at: (.updatedAt // .submittedAt // "")}`,
      )),
    ];
  }

  /** The login gh is authenticated as. */
  async viewer(): Promise<string> {
    return (await this.call(['api', 'user', '--jq', '.login'])).trim();
  }

  /**
   * A GraphQL request, the document on stdin (bodies never pass through a shell or argv). A
   * response is returned as is, partial errors included: only a request GitHub refused whole (no
   * response document) is retried, after a backoff when it was the secondary rate limit.
   */
  async graphql(
    doc: { query: string; variables: Record<string, string> },
    sleep: (ms: number) => Promise<void> = (ms) => Bun.sleep(ms),
  ): Promise<GraphqlResponse> {
    for (let attempt = 0; ; attempt += 1) {
      const result = await this.exec(['api', 'graphql', '--input', '-'], {
        input: JSON.stringify(doc),
      });
      // gh exits 1 when the response holds errors; the response still says which alias failed.
      if (result.stdout.trim().startsWith('{')) {
        const response = JSON.parse(result.stdout) as GraphqlResponse;
        if (response.data != null) return response;
      }
      const limited = SECONDARY_LIMIT.test(result.stderr) || SECONDARY_LIMIT.test(result.stdout);
      if (limited && attempt < BACKOFF_MS.length) {
        await sleep(BACKOFF_MS[attempt] ?? 0);
        continue;
      }
      throw new ScriptExit(
        1,
        `gh api graphql failed (${result.code}): ${(result.stderr || result.stdout).trim()}`,
      );
    }
  }

  /**
   * One aliased mutation per batch over `count` inputs; the error of each input that failed
   * (undefined when it succeeded), by input index. An alias refused for the request's size goes
   * again in a halved batch; one refused by the rate limit goes again after a backoff. An alias
   * that succeeded is never sent twice.
   */
  private async batched(
    count: number,
    build: (indices: readonly number[]) => { query: string; variables: Record<string, string> },
    alias: (position: number) => string,
    sleep: (ms: number) => Promise<void> = (ms) => Bun.sleep(ms),
  ): Promise<(string | undefined)[]> {
    const outcome: (string | undefined)[] = Array.from({ length: count }, () => 'not sent');
    let queue = Array.from({ length: count }, (_, i) => i);
    let size = BATCH;
    let throttled = 0;
    while (queue.length > 0) {
      const chunk = queue.slice(0, size);
      queue = queue.slice(size);
      let r: GraphqlResponse;
      try {
        r = await this.graphql(build(chunk), sleep);
      } catch (error) {
        // The request failed without a response: GitHub may or may not have applied it. Earlier
        // batches stay confirmed; this one is unknown (check before a rerun); the rest unsent.
        const why = error instanceof Error ? error.message : String(error);
        for (const index of chunk)
          outcome[index] =
            `unknown, the request failed (${why}): check the thread before sending again`;
        for (const index of queue) outcome[index] = `not sent: an earlier request failed (${why})`;
        return outcome;
      }
      const errors = errorsByAlias(r);
      const again: number[] = [];
      let limited = false;
      chunk.forEach((index, position) => {
        const name = alias(position);
        if (r.data?.[name] != null) {
          outcome[index] = undefined;
          return;
        }
        const why = errors.get(name) ?? 'no result';
        if (RESOURCE_LIMIT.test(why) && size > 1) again.push(index);
        else if (SECONDARY_LIMIT.test(why) && throttled < BACKOFF_MS.length) {
          again.push(index);
          limited = true;
        } else outcome[index] = why;
      });
      if (again.length === 0) continue;
      if (limited) {
        await sleep(BACKOFF_MS[throttled] ?? 0);
        throttled += 1;
      } else size = Math.max(1, Math.floor(size / 2));
      queue = [...again, ...queue];
    }
    return outcome;
  }

  /** Resolve threads, BATCH per mutation; the ids that failed, with why. */
  async resolveThreads(
    ids: readonly string[],
    sleep?: (ms: number) => Promise<void>,
  ): Promise<Map<string, string>> {
    const outcome = await this.batched(
      ids.length,
      (chunk) => resolveMutation(chunk.map((i) => ids[i] ?? '')),
      (p) => `s${p}`,
      sleep,
    );
    const failed = new Map<string, string>();
    outcome.forEach((why, i) => {
      if (why !== undefined) failed.set(ids[i] ?? '', why);
    });
    return failed;
  }

  /**
   * Reply to threads, BATCH per mutation, then resolve (batched too) only those whose reply was
   * posted and that asked for it: never a resolved thread without its answer. One result per
   * input, in order.
   */
  async replyAll(
    items: readonly ReplyItem[],
    sleep?: (ms: number) => Promise<void>,
  ): Promise<ReplyResult[]> {
    const replied = await this.batched(
      items.length,
      (chunk) => replyMutation(chunk.map((i) => items[i] as ReplyItem)),
      (p) => `r${p}`,
      sleep,
    );
    const toResolve = items.flatMap((item, i) =>
      replied[i] === undefined && item.resolve ? [i] : [],
    );
    const resolved = await this.batched(
      toResolve.length,
      (chunk) => resolveMutation(chunk.map((k) => items[toResolve[k] ?? 0]?.thread ?? '')),
      (p) => `s${p}`,
      sleep,
    );
    const resolveError = new Map(toResolve.map((i, k) => [i, resolved[k]] as const));
    return items.map((item, i) => {
      const posted = replied[i] === undefined;
      const error = posted ? resolveError.get(i) : replied[i];
      return {
        thread: item.thread,
        posted,
        resolved: posted && item.resolve && resolveError.get(i) === undefined,
        ...(error === undefined ? {} : { error }),
      };
    });
  }

  /** The number of the PR of the checked-out branch. */
  async currentPr(): Promise<number> {
    return (await this.json<{ number: number }>(['pr', 'view', '--json', 'number'])).number;
  }

  /** The newest Actions run of each workflow on a commit (a re-run keeps its run's id). */
  async runsOf(head: string): Promise<RunInfo[]> {
    const out = await this.call([
      'api',
      '--paginate',
      `repos/{owner}/{repo}/actions/runs?head_sha=${head}&per_page=100`,
      '--jq',
      `.workflow_runs[] | ${RUN_JQ}`,
    ]);
    const newest = new Map<string, RunInfo>();
    for (const r of jsonLines<RunInfo>(out)) {
      const seen = newest.get(r.workflowId);
      if (seen === undefined || Number(r.id) > Number(seen.id)) newest.set(r.workflowId, r);
    }
    return [...newest.values()];
  }

  /** Runs, newest first: one page (at most 100) of `path` under actions/, `runs` or
   * `workflows/<file>/runs`, with its query. */
  async runRows(path: string): Promise<RunRow[]> {
    const jq = `.workflow_runs[] | ${RUN_ROW_JQ}`;
    return jsonLines<RunRow>(
      await this.call(['api', `repos/{owner}/{repo}/actions/${path}`, '--jq', jq]),
    );
  }

  /** The newest commit of `ref`, or the newest of it that touched `path`; undefined: none did. */
  async lastCommit(ref: string, path?: string): Promise<Commit | undefined> {
    const at = path === undefined ? '' : `&path=${encodeURIComponent(path)}`;
    const [commit] = jsonLines<Commit>(
      await this.call([
        'api',
        `repos/{owner}/{repo}/commits?sha=${encodeURIComponent(ref)}&per_page=1${at}`,
        '--jq',
        '.[] | {sha, title: (.commit.message | split("\\n")[0]), at: .commit.committer.date} | @json',
      ]),
    );
    return commit;
  }

  /** What is open, newest first: `gh issue list` or `gh pr list`. */
  async open(
    what: 'issue' | 'pr',
  ): Promise<{ number: number; title: string; createdAt: string }[]> {
    const fields = 'number,title,createdAt';
    return this.json([what, 'list', '--state', 'open', '--limit', '50', '--json', fields]);
  }

  /** The release GitHub calls the latest; undefined while there is none. */
  async latestRelease(): Promise<{ tagName: string; publishedAt: string } | undefined> {
    const path = 'repos/{owner}/{repo}/releases/latest';
    const jq = '{tagName: .tag_name, publishedAt: .published_at}';
    try {
      return await this.json(['api', path, '--jq', jq]);
    } catch (error) {
      if (error instanceof ScriptExit && error.message.includes('HTTP 404')) return undefined;
      throw error;
    }
  }

  async runInfo(run: string): Promise<RunInfo> {
    const [info] = jsonLines<RunInfo>(
      await this.call(['api', `repos/{owner}/{repo}/actions/runs/${run}`, '--jq', RUN_JQ]),
    );
    if (info === undefined) throw new ScriptExit(EXIT.red, `gh api: no run ${run}`);
    return info;
  }

  /**
   * Every job of one attempt of a run, the one this command saw (never "the latest": a re-run
   * started meanwhile is another attempt), with each step that neither succeeded nor was skipped.
   */
  async jobsOf(run: string, attempt: number): Promise<JobInfo[]> {
    return jsonLines<JobInfo>(
      await this.call([
        'api',
        '--paginate',
        `repos/{owner}/{repo}/actions/runs/${run}/attempts/${attempt}/jobs?per_page=100`,
        '--jq',
        '.jobs[] | {id: (.id | tostring), name, status, conclusion: (.conclusion // ""), steps: [.steps[] | select(.conclusion != "success" and .conclusion != "skipped") | {name, conclusion: (.conclusion // .status)}]} | @json',
      ]),
    );
  }

  /** A job's whole log, raw (colour codes kept: the reader strips them), written to `file`. */
  async jobLog(job: string, file: string): Promise<void> {
    const path = `repos/{owner}/{repo}/actions/jobs/${job}/logs`;
    // What gh says of a failure goes to the file too: run() keeps no output it logs.
    const said = async (): Promise<string> =>
      existsSync(file) ? await Bun.file(file).slice(0, 4096).text() : '';
    // A gh of today refuses colour codes without the flag; an older one does not know the flag.
    let got = await this.exec(['api', '--allow-escape-sequences', path], { logFile: file });
    if (got.code !== 0 && (await said()).startsWith('unknown flag:'))
      got = await this.exec(['api', path], { logFile: file });
    if (got.code !== 0) {
      const why = (await said()).split('\n').find((l) => l.trim() !== '') ?? got.stderr.trim();
      throw new ScriptExit(EXIT.red, `gh api ${path} failed (${got.code}): ${why}`);
    }
  }

  /** The failed jobs of an Actions run, with how many steps each recorded. */
  async failedJobs(run: string): Promise<FailedJob[]> {
    const v = await this.json<{
      jobs: { databaseId: number; name: string; conclusion: string; steps: unknown[] }[];
    }>(['run', 'view', run, '--json', 'jobs']);
    return v.jobs
      .filter((j) => j.conclusion === 'failure')
      .map((j) => ({ run, job: String(j.databaseId), name: j.name, steps: j.steps.length }));
  }
}
