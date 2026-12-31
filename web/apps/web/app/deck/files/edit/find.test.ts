import { expect, test } from 'bun:test';
import { hitFrom, hitsOf, MOST_HITS, samesOf, wordsFrom } from './find';

test('words are found as they are typed: no sign means something else', () => {
  expect(hitsOf('a.b axb A.B', 'a.b', false)).toEqual([0, 8]);
  expect(hitsOf('a.b axb A.B', 'a.b', true)).toEqual([0]);
  for (const sign of ['(', '[', '{', '\\', '^', '$', '*', '+', '?', '|', ')', ']', '}', '/', '-']) {
    expect(hitsOf(`x${sign}y`, sign, true)).toEqual([1]);
  }
  expect(hitsOf('aaaa', 'aa', true)).toEqual([0, 2]);
  expect(hitsOf('text', '', true)).toEqual([]);
  // A sign of two halves is one, and none of the halves is found alone.
  expect(hitsOf('🚀🚀', '🚀', false)).toEqual([0, 2]);
  expect(hitsOf('a'.repeat(MOST_HITS + 5), 'a', true)).toHaveLength(MOST_HITS);
});

test('the same word is found, and not inside of a longer one', () => {
  expect(samesOf('id ids id2 my_id id. $id id', 'id')).toEqual([0, 17, 25]);
  expect(samesOf('$id id', '$id')).toEqual([0]);
  expect(samesOf('größe groß größe', 'größe')).toEqual([0, 11]);
  expect(samesOf('a + b', '+')).toEqual([]);
  expect(samesOf('a b', '')).toEqual([]);
});

test('the search begins where somebody is, and goes round', () => {
  expect([hitFrom([3, 9], 4), hitFrom([3, 9], 3), hitFrom([3, 9], 10), hitFrom([], 0)]).toEqual([
    1,
    0,
    0,
    undefined,
  ]);
});

test('what is marked is looked for when it is of one line', () => {
  expect(['word', ' a b', '  ', '', 'a\nb', 'a'.repeat(201)].map(wordsFrom)).toEqual([
    'word',
    ' a b',
    undefined,
    undefined,
    undefined,
    undefined,
  ]);
});
