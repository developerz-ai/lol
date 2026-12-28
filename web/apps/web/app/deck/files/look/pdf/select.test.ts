import { expect, test } from '@ultimat3/testing';
import { aPage, El } from '../testing/page';
import { holdSelection } from './select';

/** Three words, the floor under them, and a selection from one to another. */
const lines = () => {
  const words = new El('div');
  const [one, two, three] = [new El('span'), new El('span'), new El('span')];
  const floor = new El('div');
  words.append(one, two, three, floor);
  const closing = new AbortController();
  holdSelection(words as never, floor as never, closing.signal);
  const order = () => words.children.map((child) => [one, two, three, floor].indexOf(child as El));
  const select = (from: El, to: El | null) => {
    const selection = { anchorNode: from, focusNode: to };
    Object.assign(document, { getSelection: () => selection });
    document.dispatchEvent(new Event('selectionchange'));
  };
  return { words, one, two, three, floor, order, select, close: () => closing.abort() };
};

test('the floor lies beside the word a selection has reached, until the mouse is let go', () => {
  using _ = aPage({ Element: El });
  const { words, one, two, three, floor, order, select, close } = lines();
  // Selected by the keys, or in another place: nothing is moved.
  select(one, two);
  expect(order()).toEqual([0, 1, 2, 3]);
  words.fire('pointerdown');
  expect(words.dataset.selecting).toBe('true');
  select(one, two);
  expect(order()).toEqual([0, 1, 3, 2]);
  // Upwards it lies before the word.
  select(three, two);
  expect(order()).toEqual([0, 3, 1, 2]);
  // Over blank paper, or out of the page, it stays.
  for (const nowhere of [words, floor, new El('p'), null]) select(three, nowhere);
  expect(order()).toEqual([0, 3, 1, 2]);
  document.dispatchEvent(new Event('pointerup'));
  expect([order(), words.dataset.selecting]).toEqual([[0, 1, 2, 3], undefined]);
  close();
  words.fire('pointerdown');
  expect(words.dataset.selecting).toBeUndefined();
});
