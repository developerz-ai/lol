import { expect, test } from 'bun:test';
import { createEarly } from './early';

test('nothing typed is nothing to give', () => {
  const early = createEarly();
  early.moved('new:1', 'r/1');
  expect([early.of('r/1'), early.take('r/1')]).toEqual(['', '']);
});

test('what was typed goes to the terminal that took the place, once, and to no other', () => {
  const early = createEarly();
  early.put('new:1', 'cd /srv\nls');
  expect(early.of('new:1')).toBe('cd /srv\nls');
  expect(early.take('r/other')).toBe('');
  early.moved('new:1', 'r/1');
  expect(early.of('new:1')).toBe('');
  // As the key Enter says it.
  expect(early.take('r/1')).toBe('cd /srv\rls');
  expect(early.take('r/1')).toBe('');
});

test('typed on while it came: the terminal has all of it', () => {
  const early = createEarly();
  early.put('new:1', 'l');
  early.put('new:1', 'ls');
  early.moved('new:1', 'r/1');
  early.put('r/1', `${early.of('r/1')} -a`);
  expect(early.take('r/1')).toBe('ls -a');
});

test('of a place that came to nothing nothing is left for the next one', () => {
  const early = createEarly();
  early.put('new', 'rm -r x\n');
  early.drop('new');
  early.moved('new', 'r/1');
  expect(early.take('r/1')).toBe('');
});
