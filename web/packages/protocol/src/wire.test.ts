import { expect, test } from 'bun:test';
import { readTermFrame, termFrame } from './wire';

test('a frame too short for a terminal number is refused', () => {
  expect(readTermFrame(new Uint8Array([0, 0, 1]))).toBeNull();
});

test('a frame gives back its terminal and bytes, also out of a larger buffer', () => {
  const frame = termFrame(70_000, new Uint8Array([1, 2, 3]));
  const inside = new Uint8Array([9, 9, ...frame]).subarray(2);
  expect(readTermFrame(inside)).toEqual({ term: 70_000, data: new Uint8Array([1, 2, 3]) });
});
