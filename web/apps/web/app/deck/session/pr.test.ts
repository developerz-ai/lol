import { describe, expect, test } from 'bun:test';
import { deckStrings } from '@web/i18n/deck';
import type { Pr } from '@web/protocol';
import { translatorOf } from '../parts/translator';
import { foldPrs, prState } from './pr';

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
