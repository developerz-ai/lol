// GitHub through the `gh` CLI (its login; no token handling here), through a Runner so tests use
// a fake. Each read is one call; a failed call ends the script naming the command, never reads as
// "nothing there".

import type { Runner, RunOptions, RunResult } from './exec';
import { EXIT, ScriptExit } from './exit';

export interface PrView {
  readonly number: number;
  readonly url: string;
  readonly head: string;
  readonly headRef: string;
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
}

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
      nodes{id isResolved path line comments(last:1){totalCount nodes{author{login}}}}}}}}`;

const RESOLVE_MUTATION = `mutation($id:ID!){resolveReviewThread(input:{threadId:$id}){thread{isResolved}}}`;

/** The run and job ids in an Actions job URL. */
export function actionsJob(link: string): { run: string; job: string } | undefined {
  const match = /\/actions\/runs\/(\d+)\/job\/(\d+)/.exec(link);
  return match === null ? undefined : { run: match[1] ?? '', job: match[2] ?? '' };
}

export class Gh {
  /**
   * `left` bounds every call: the milliseconds the caller still has, or undefined for no limit.
   * A call past it ends the script with exit 2 (timed out), never a hang.
   */
  constructor(
    private readonly run: Runner,
    private readonly cwd: string = process.cwd(),
    private readonly left: () => number | undefined = () => undefined,
  ) {}

  private async exec(args: readonly string[], extra: RunOptions = {}): Promise<RunResult> {
    const ms = this.left();
    if (ms !== undefined && ms <= 0) throw new ScriptExit(EXIT.timeout, 'bin/pr-wait: timed out');
    const result = await this.run(['gh', ...args], {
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
      state: string;
      mergeable: string;
    }>(['pr', 'view', String(pr), '--json', 'number,url,headRefOid,headRefName,state,mergeable']);
    return {
      number: v.number,
      url: v.url,
      head: v.headRefOid,
      headRef: v.headRefName,
      state: v.state,
      mergeable: v.mergeable,
    };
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

  /** The body of the newest review by exactly `login` whose body passes `keep`, or undefined. */
  async latestReviewBody(
    pr: number,
    login: string,
    keep: (body: string) => boolean,
  ): Promise<string | undefined> {
    // Every page (oldest first): the newest review can be past the first hundred.
    const out = await this.call([
      'api',
      '--paginate',
      `repos/{owner}/{repo}/pulls/${pr}/reviews?per_page=100`,
      '--jq',
      '.[] | {login: (.user.login // ""), body} | @json',
    ]);
    let newest: string | undefined;
    for (const text of out.split('\n')) {
      if (text.trim() === '') continue;
      const r = JSON.parse(text) as { login: string; body: string };
      // The exact account: a look-alike login must never pass for the reviewer.
      if (r.login === login && keep(r.body)) newest = r.body;
    }
    return newest;
  }

  /** Every review thread, all pages (GraphQL, 100 per page). */
  async threads(pr: number): Promise<(Thread & { resolved: boolean })[]> {
    const repo = (
      await this.call(['repo', 'view', '--json', 'nameWithOwner', '-q', '.nameWithOwner'])
    ).trim();
    const [owner, name] = repo.split('/');
    const out = await this.call([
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
      `query=${THREADS_QUERY}`,
      '--jq',
      '.data.repository.pullRequest.reviewThreads.nodes[] | {id, isResolved, path, line, comments: .comments.totalCount, lastAuthor: (.comments.nodes[0].author.login // "")} | @json',
    ]);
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
      };
      if (seen.has(t.id)) continue;
      seen.add(t.id);
      threads.push({
        id: t.id,
        path: t.path,
        line: t.line,
        comments: t.comments,
        lastAuthor: t.lastAuthor,
        resolved: t.isResolved,
      });
    }
    return threads;
  }

  /** The login gh is authenticated as. */
  async viewer(): Promise<string> {
    return (await this.call(['api', 'user', '--jq', '.login'])).trim();
  }

  async resolveThread(id: string): Promise<void> {
    await this.call(['api', 'graphql', '-f', `id=${id}`, '-f', `query=${RESOLVE_MUTATION}`]);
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

  /** The failed steps' log of one job, written to `file`: a noisy job is never held in memory. */
  async failedLog(run: string, job: string, file: string): Promise<void> {
    await this.call(['run', 'view', run, '--job', job, '--log-failed'], { logFile: file });
  }
}
