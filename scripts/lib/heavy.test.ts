import { expect, test } from 'bun:test';
import { heavyWrap } from './heavy';

const argv = ['cmake', '--build', '--preset', 'debug'];
const found = (): string => '/usr/local/bin/heavy';
const missing = (): null => null;

test('inside a held slot, in CI or without heavy: the command runs as is', () => {
  expect(heavyWrap(argv, { ULTIMATE_HEAVY_HOLD: '/x' }, found)).toEqual(argv);
  expect(heavyWrap(argv, { GITHUB_ACTIONS: 'true' }, found)).toEqual(argv);
  expect(heavyWrap(argv, {}, missing)).toEqual(argv);
});

test('on a shared box: queued through heavy', () => {
  expect(heavyWrap(argv, {}, found)).toEqual(['heavy', ...argv]);
});
