// What a review round has to answer, read from GitHub's raw items (gh.ts reviewItems): the open
// review threads, and the conversation comments and review summaries we have not answered yet.
// Pure: bin/pr-threads reads GitHub and writes the files, this decides.

import { join } from 'node:path';
import { usage } from './exit';
import type { RawItem } from './gh';

export type Severity = 'critical' | 'major' | 'minor' | 'nit' | '-';

/** One line of bin/pr-threads --json, and of each --split file. */
export interface Entry {
  /** thread: a review thread (the one kind bin/pr-reply answers) · comment · review */
  readonly kind: RawItem['kind'];
  /** PRRT_… for a thread, IC_… for a comment, PRR_… for a review. */
  readonly thread: string;
  readonly path: string;
  readonly line: number | null;
  readonly severity: Severity;
  readonly title: string;
  /** The finding, HTML comments (`<!-- … -->`) stripped. */
  readonly body: string;
  readonly author: string;
  readonly is_bot: boolean;
  /** The newest word on it is ours: answered, waiting to be resolved (or for the reviewer). */
  readonly last_is_ours: boolean;
}

export const stripHtmlComments = (body: string): string =>
  body.replace(/<!--[\s\S]*?-->/g, '').trim();

// A finding opens with its severity in bold, after an optional marker: "🚫 **critical · bug** …".
const HEADER = /^[^\p{L}\p{N}*]*\*\*([^*]+)\*\*\s*(.*)$/u;
const LEVEL = /^(critical|major|minor|nit)\b/i;

const firstLine = (body: string): string =>
  body
    .split('\n')
    .find((l) => l.trim() !== '')
    ?.trim() ?? '';

/** critical · major · minor · nit from the bold header; a 🚫 without one is critical; else "-". */
export function severity(body: string): Severity {
  const first = firstLine(stripHtmlComments(body));
  const level = LEVEL.exec(HEADER.exec(first)?.[1]?.trim() ?? '')?.[1];
  if (level !== undefined) return level.toLowerCase() as Severity;
  return first.includes('🚫') ? 'critical' : '-';
}

/**
 * The first line, its header as words without the level (the severity carries it):
 * "🚫 **critical · bug** If gh repo create fails …" → "bug: If gh repo create fails …".
 */
export function title(body: string): string {
  const first = firstLine(stripHtmlComments(body));
  const m = HEADER.exec(first);
  if (m === null) return first;
  const header = (m[1] ?? '').trim().replace(/^(?:critical|major|minor|nit)\b\s*(?:·\s*)?/i, '');
  const rest = m[2]?.trim() ?? '';
  return [header, rest].filter((x) => x !== '').join(': ');
}

/**
 * What is still to answer. A thread: unresolved (every thread with `all`). A comment or a review
 * with a body, by someone else: open until we write after its last edit, a conversation comment
 * of ours for a comment, any comment or review of ours (a thread reply is one) for a review.
 */
export function openEntries(raw: readonly RawItem[], me: string, all: boolean): Entry[] {
  const ours = raw.filter((r) => r.kind !== 'thread' && r.author === me);
  const newest = (kinds: readonly RawItem['kind'][]): string =>
    ours
      .filter((r) => kinds.includes(r.kind))
      .map((r) => r.at)
      .sort()
      .at(-1) ?? '';
  const answeredBy = { comment: newest(['comment']), review: newest(['comment', 'review']) };
  const out: Entry[] = [];
  for (const r of raw) {
    const body = stripHtmlComments(r.body);
    let answered = r.lastAuthor === me;
    if (r.kind === 'thread') {
      if (r.resolved && !all) continue;
    } else {
      if (r.author === me || body === '') continue;
      answered = answeredBy[r.kind] > r.at;
      if (answered && !all) continue;
    }
    out.push({
      kind: r.kind,
      thread: r.id,
      path: r.path,
      line: r.line,
      severity: severity(r.body),
      title: title(r.body),
      body,
      author: r.author,
      is_bot: r.isBot,
      last_is_ours: answered,
    });
  }
  return out;
}

export interface Rule {
  readonly owner: string;
  readonly paths: readonly string[];
}

/** Names --split may not use: they are the files it writes for what no rule owns. */
export const UNASSIGNED = 'unassigned';
export const CONVERSATION = 'conversation';

export function parseRules(text: string): Rule[] {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch (error) {
    throw usage(`bin/pr-threads: the rules file is not JSON: ${String(error)}`);
  }
  if (!Array.isArray(doc) || doc.length === 0)
    throw usage('bin/pr-threads: the rules file must be a non-empty JSON array');
  return doc.map((entry, i) => {
    const e = entry as { owner?: unknown; paths?: unknown };
    if (typeof e.owner !== 'string' || !/^[A-Za-z0-9][\w.-]*$/.test(e.owner))
      throw usage(`bin/pr-threads: rule ${i} needs an "owner" usable as a file name`);
    if (e.owner === UNASSIGNED || e.owner === CONVERSATION)
      throw usage(`bin/pr-threads: rule ${i}: "${e.owner}" is the name of a file it writes`);
    if (
      !Array.isArray(e.paths) ||
      e.paths.length === 0 ||
      !e.paths.every((p) => typeof p === 'string' && p !== '')
    )
      throw usage(`bin/pr-threads: rule ${i} needs "paths": a non-empty list of globs`);
    // One owner over several rules is one file: its rules are still tried in order.
    return { owner: e.owner, paths: e.paths as string[] };
  });
}

/**
 * Each thread to the first rule with a glob matching its path; the rest under UNASSIGNED; the
 * comments and reviews (no path) under CONVERSATION. Every owner is in the map, empty or not, so
 * a file from an earlier round is always overwritten.
 */
export function splitEntries(
  entries: readonly Entry[],
  rules: readonly Rule[],
): Map<string, Entry[]> {
  const globs = rules.map((r) => ({ owner: r.owner, globs: r.paths.map((p) => new Bun.Glob(p)) }));
  const out = new Map<string, Entry[]>([
    ...rules.map((r) => [r.owner, []] as [string, Entry[]]),
    [UNASSIGNED, []],
    [CONVERSATION, []],
  ]);
  for (const e of entries) {
    const owner =
      e.kind !== 'thread'
        ? CONVERSATION
        : (globs.find((r) => r.globs.some((g) => g.match(e.path)))?.owner ?? UNASSIGNED);
    out.get(owner)?.push(e);
  }
  return out;
}

/**
 * Where the rounds of one PR go: tmp/lol/pr-threads/<owner>/<name>/<pr>, owner and name as their
 * own path parts (a joined name could be two repos'). Each --split makes a fresh <UTC stamp>/
 * inside it, and nothing there is ever deleted by a script.
 */
export const roundsDir = (repo: string, pr: number): string => {
  const [owner = '', name = ''] = repo.split('/');
  return join('tmp/lol/pr-threads', owner, name, String(pr));
};

/** 20261219T083106Z: a round's directory name, sortable, from the UTC time. */
export const stamp = (at: Date): string =>
  at
    .toISOString()
    .replace(/[-:]/g, '')
    .replace(/\.\d+Z$/, 'Z');
