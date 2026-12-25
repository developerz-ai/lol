import { expect, test } from 'bun:test';
import { spanTo, wordAt } from './select';

const line = 'see https://box-1.example.com/x (or "src/main.cpp")';

test('beside a word there is one cell', () => {
  expect(wordAt(line, 3, 7)).toEqual({ col: 3, row: 7, length: 1 });
  expect(wordAt('', 5, 0)).toEqual({ col: 5, row: 0, length: 1 });
});

test('a link and a path are one word', () => {
  const link = wordAt(line, 12, 0);
  expect(line.slice(link.col, link.col + link.length)).toBe('https://box-1.example.com/x');
  const path = wordAt(line, 40, 0);
  expect(line.slice(path.col, path.col + path.length)).toBe('src/main.cpp');
  expect(wordAt('ls', 0, 2)).toEqual({ col: 0, row: 2, length: 2 });
});

test('it goes on over lines, forwards and back', () => {
  const word = { col: 4, row: 2, length: 3 };
  expect(spanTo(word, { col: 5, row: 2 }, 80)).toEqual(word);
  expect(spanTo(word, { col: 1, row: 3 }, 80)).toEqual({ col: 4, row: 2, length: 78 });
  expect(spanTo(word, { col: 79, row: 1 }, 80)).toEqual({ col: 79, row: 1, length: 8 });
});
