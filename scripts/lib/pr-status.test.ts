import { describe, expect, test } from 'bun:test';
import { parseDzReview } from './dz';
import type { PrFacts } from './pr-status';
import { exitFor, prStatus } from './pr-status';

const head = 'b'.repeat(40);
const dzBody = (h: string, critical = 0, major = 0): string =>
  `<!-- dz-reviewed-head: ${h} -->\n**Verdict: Commented.**\nCritical ${critical} · Major ${major} · Minor 0 · Nit 0`;
const facts = (over: Partial<PrFacts> = {}): PrFacts => {
  const body = 'dzBody' in over ? over.dzBody : dzBody(head);
  return {
    pr: {
      number: 7,
      url: 'u',
      head,
      headRef: 'feat/x',
      base: 'main',
      state: 'OPEN',
      mergeable: 'MERGEABLE',
    },
    checks: [
      { name: 'check', bucket: 'pass', link: '' },
      { name: 'developerz.ai review', bucket: 'pass', link: '' },
    ],
    failedJobs: [],
    required: ['check'],
    requireDz: false,
    unresolvedThreads: 0,
    waitedMs: 0,
    ...over,
    dzBody: body,
    dz: 'dz' in over ? over.dz : body === undefined ? undefined : parseDzReview(body),
  };
};
const verdict = (over: Partial<PrFacts> = {}): string => prStatus(facts(over)).verdict;

describe('prStatus: everything that is not green', () => {
  test('"Changes requested" on this head blocks, even with clean counts', () => {
    const body = dzBody(head).replace('Commented.', 'Changes requested.');
    expect(verdict({ dzBody: body })).toBe('threads');
  });

  test('closed or conflicting is unmergeable', () => {
    expect(verdict({ pr: { ...facts().pr, state: 'CLOSED' } })).toBe('unmergeable');
    expect(verdict({ pr: { ...facts().pr, mergeable: 'CONFLICTING' } })).toBe('unmergeable');
  });

  test('a failed check is failing; failed jobs that never ran are infra', () => {
    const checks = [{ name: 'gcc', bucket: 'fail', link: '' }];
    expect(verdict({ checks, failedJobs: [{ run: '1', job: '2', name: 'gcc', steps: 5 }] })).toBe(
      'failing',
    );
    expect(verdict({ checks, failedJobs: [{ run: '1', job: '2', name: 'gcc', steps: 0 }] })).toBe(
      'infra',
    );
    expect(verdict({ checks: [{ name: 'gcc', bucket: 'cancel', link: '' }] })).toBe('failing');
  });

  test('nothing registered is pending, then stalled after 15 minutes; pending past 2 hours stalls', () => {
    expect(verdict({ checks: [] })).toBe('pending');
    expect(verdict({ checks: [], waitedMs: 15 * 60_000 })).toBe('stalled');
    const running = [{ name: 'check', bucket: 'pending', link: '' }];
    expect(verdict({ checks: running })).toBe('pending');
    expect(verdict({ checks: running, waitedMs: 2 * 3_600_000 })).toBe('stalled');
  });

  test('a required check not registered yet is pending, not green', () => {
    expect(verdict({ checks: [{ name: 'changes', bucket: 'pass', link: '' }] })).toBe('pending');
  });

  test('developerz.ai: not reviewed or an older head is pending; findings or unreadable are threads', () => {
    expect(verdict({ dzBody: undefined })).toBe('pending');
    expect(verdict({ dzBody: dzBody('c'.repeat(40)) })).toBe('pending');
    expect(verdict({ dzBody: dzBody(head, 0, 2) })).toBe('threads');
    const approved = (h: string): string =>
      `<!-- dz-reviewed-head: ${h} -->\n**Verdict: Approved.**\n4 file(s), 0 finding(s).`;
    expect(verdict({ dzBody: approved(head) })).toBe('green');
    expect(verdict({ dzBody: approved('c'.repeat(40)) })).toBe('pending');
    expect(
      verdict({ dzBody: `<!-- dz-reviewed-head: ${head} -->\n**Verdict: Changes requested.**` }),
    ).toBe('threads');
  });

  test('a repo reviewed by developerz.ai: green checks without its review are pending', () => {
    expect(
      verdict({
        requireDz: true,
        dzBody: undefined,
        checks: [{ name: 'check', bucket: 'pass', link: '' }],
      }),
    ).toBe('pending');
  });

  test('an unresolved thread holds the merge', () => {
    expect(verdict({ unresolvedThreads: 1 })).toBe('threads');
  });
});

describe('prStatus: green', () => {
  test('checks passed, the head reviewed clean, no thread', () => {
    expect(verdict()).toBe('green');
  });

  test('no developerz.ai on this repo: green checks and no thread are enough', () => {
    expect(
      verdict({ dzBody: undefined, checks: [{ name: 'check', bucket: 'pass', link: '' }] }),
    ).toBe('green');
  });

  test('exit codes: 0 green, 2 pending, 1 the rest', () => {
    expect(exitFor('green')).toBe(0);
    expect(exitFor('pending')).toBe(2);
    for (const v of ['failing', 'infra', 'threads', 'unmergeable', 'stalled'] as const)
      expect(exitFor(v)).toBe(1);
  });
});
