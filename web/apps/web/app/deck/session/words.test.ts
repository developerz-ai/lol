import { expect, test } from 'bun:test';
import { deckStrings } from '@web/i18n/deck';
import { translatorOf } from '../parts/translator';
import { clock, deeds, lasted, modelName, money, tokens, verbOf } from './words';

const t = translatorOf(deckStrings);

test('what nobody knows has no price, and what lol counted itself says so', () => {
  expect(money(t, null, true)).toBeUndefined();
  expect(money(t, 0.1, false)).toBe('$0.10');
  expect(money(t, 3.1, true)).toBe('~$3.10');
});

test('the hour today, the day too for another one, in the reader’s zone', () => {
  const at = Date.UTC(2026, 11, 24, 23, 5);
  expect(clock('en', at, at + 60_000, 'UTC')).toBe('23:05');
  expect(clock('en', at, at + 3_600_000, 'UTC')).toBe('Dec 24, 23:05');
  expect(clock('en', at, at + 3_600_000, 'Europe/Berlin')).toBe('00:05');
});

test('what was done is one sentence', () => {
  expect(
    deeds(t, [
      { deed: 'read', count: 1 },
      { deed: 'test', count: 2 },
    ]),
  ).toBe('Read 1 file, ran the tests 2 times');
  expect(verbOf({ name: 'bash', args: { command: 'bun test' } })).toBe('run');
});

test('short forms', () => {
  expect(modelName('router/z-ai/glm-5.4')).toBe('glm-5.4');
  expect(modelName('glm')).toBe('glm');
  expect(tokens(t, 1_240_000)).toBe('1.2M');
  expect(lasted(t, 5000, 0)).toBe('0s');
});
