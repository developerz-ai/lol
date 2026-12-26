import { expect, test } from 'bun:test';
import { parseMarkdown } from '@ultimat3/ui';
import { createReader } from './reading';

/** Each ends or goes on over a blank line in a way of its own. */
const PARTS = [
  'The **cart** counts it once, see `src/cart.ts:12`.\n\n',
  'Two lines,\nand a hard  \nbreak.\n\n',
  '**All bold** at the start.\n\n',
  '- one\n- two\n\n',
  '- a loose one\n\n- and its second\n\n  with more under it\n\n',
  '1. one\n\n2. two\n\n',
  '12 is a number and no item\n\n',
  '- in it a fence\n\n  ```ts\n  const a = 1;\n\nleft the item\n\n',
  '```ts\nconst a = 1;\n\nconst b = 2;\n\n# no heading\n```\n\n',
  '~~~\n```\n\nstill code\n~~~\n\n',
  '    indented\n\n    and on\n\n',
  '> a quote\n\n> another\n\n',
  '| a | b |\n|---|---|\n| 1 |\n\n',
  '# A heading\n',
  'Underlined\n---\n\n',
  '***\n\n',
  '\n\n  \n',
  '-\n\n',
  '```\nnever closed\n\nText that is code\n\n',
];

/** The same numbers each time. */
const dice = (seed: number) => {
  let now = seed;
  return (sides: number): number => {
    now = (now * 1_103_515_245 + 12_345) % 2_147_483_648;
    return Math.floor((now / 2_147_483_648) * sides);
  };
};

test('however a text comes in, what is read is what the whole of it says', () => {
  const roll = dice(7);
  for (let round = 0; round < 60; round += 1) {
    const text = Array.from({ length: 12 }, () => PARTS[roll(PARTS.length)]).join('');
    const read = createReader();
    for (let at = 0; at <= text.length; at += 1 + roll(9)) {
      const sofar = text.slice(0, at);
      expect(read(sofar)).toEqual(parseMarkdown(sofar));
    }
    expect(read(text)).toEqual(parseMarkdown(text));
  }
});

test('a text that is another, or shorter, is read from its start', () => {
  const read = createReader();
  read('One.\n\nTwo.\n\nThree.');
  expect(read('Else.\n\nTwo.')).toEqual(parseMarkdown('Else.\n\nTwo.'));
  expect(read('One.')).toEqual(parseMarkdown('One.'));
  expect(read('One.\r\n\r\nTwo.')).toEqual(parseMarkdown('One.\r\n\r\nTwo.'));
});

test('what was read stays the same object, and a long reply costs its length, not its square', () => {
  let chars = 0;
  const read = createReader((text) => {
    chars += text.length;
    return parseMarkdown(text);
  });
  const text = PARTS.slice(0, 5).join('').repeat(200);
  const first = read(text.slice(0, 1000))[0];
  chars = 0;
  const step = 40;
  for (let at = 1000; at <= text.length; at += step) read(text.slice(0, at));
  expect(read(text)[0]).toBe(first as never);
  expect(text.length).toBeGreaterThan(30_000);
  // Each batch reads the block that grows, once or twice; read whole it would be 400 times this.
  expect(chars).toBeLessThan((text.length / step) * 1000);
});
