import { describe, expect, test } from 'bun:test';
import { deckStrings } from '@web/i18n/deck';
import type { Pr } from '@web/protocol';
import { translatorOf } from '../parts/translator';
import { foldPrs, isSamePr, prState } from './pr';

const pr = (number: number, state: string): Pr => ({ number, state });
const numbers = (prs: readonly Pr[]) => prs.map(({ number }) => number);

describe('foldPrs', () => {
  test('a few stand as they came, merged or not', () => {
    const prs = [pr(1, 'merged'), pr(2, 'open')];
    expect(foldPrs(prs)).toEqual({ folded: [], shown: prs });
    expect(foldPrs([])).toEqual({ folded: [], shown: [] });
  });

  test('of many the open ones stand, in their order', () => {
    const over = [1, 2, 3, 4, 5].map((number) => pr(number, 'merged'));
    const { folded, shown } = foldPrs([...over, pr(6, 'open'), pr(7, 'CLOSED'), pr(8, 'draft')]);
    expect(numbers(folded)).toEqual([1, 2, 3, 4, 5, 7]);
    expect(numbers(shown)).toEqual([6, 8]);
  });
});

describe('isSamePr', () => {
  const at = (repo: string, number = 7) => `https://github.com/${repo}/pull/${number}`;
  /** As the server tells of the branch's. */
  const branch: Pr = { number: 7, state: 'open', url: at('org/a') };

  test('by its address, or by its repository and number', () => {
    expect(isSamePr({ ...branch, state: 'merged', title: 'cart' }, branch)).toBe(true);
    expect(isSamePr({ number: 7, state: 'open', repo: 'Org/A' }, branch)).toBe(true);
    expect(isSamePr({ number: 7, state: 'open', repo: 'org/a', url: at('org/a') }, branch)).toBe(
      true,
    );
  });

  test('two repositories can have the same number', () => {
    expect(isSamePr({ number: 7, state: 'open', repo: 'org/b' }, branch)).toBe(false);
    expect(isSamePr({ number: 7, state: 'open', url: at('org/b') }, branch)).toBe(false);
    expect(isSamePr({ number: 8, state: 'open', url: at('org/a', 8) }, branch)).toBe(false);
    expect(isSamePr(branch, undefined)).toBe(false);
    // Nor is one on another server the same, as long as both say where they are.
    const elsewhere = 'https://git.acme.example/org/a/pull/7';
    expect(isSamePr({ number: 7, state: 'open', url: elsewhere }, branch)).toBe(false);
    expect(isSamePr({ number: 7, state: 'open', repo: 'org/a', url: elsewhere }, branch)).toBe(
      false,
    );
  });

  test('one that says neither is known only among those of the same task', () => {
    const bare = pr(7, 'open');
    expect(isSamePr(bare, branch)).toBe(false);
    expect(isSamePr(bare, { ...bare, title: 'cart' })).toBe(true);
    expect(isSamePr(bare, { ...bare, repo: 'org/b' })).toBe(false);
  });
});

test('a state has its word, and one nobody knows is shown as it came', () => {
  const t = translatorOf(deckStrings);
  const words = ['strange', 'MERGED', 'open', 'closed', 'draft', 'asked to merge'];
  expect(words.map((state) => prState(t, state))).toEqual([
    'strange',
    'merged',
    'open',
    'closed',
    'draft',
    'asked to merge',
  ]);
});
