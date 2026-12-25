import { expect, test } from 'bun:test';
import { deckStrings } from '@web/i18n/deck';
import type { Step, StepId, StepState } from '@web/protocol';
import { translatorOf } from '../parts/translator';
import { isUnfinished, stepName, stepWord } from './steps';

const t = translatorOf(deckStrings);
const IDS: readonly StepId[] = [
  'connect',
  'system',
  'memory',
  'lol',
  'providers',
  'github',
  'workspace',
];
const steps = (state: (at: number) => StepState): readonly Step[] =>
  IDS.map((id, at) => ({ id, state: state(at), startedAt: null }) as unknown as Step);

test('a step that failed is unfinished; one skipped counts only when it says why', () => {
  expect(isUnfinished(steps(() => 'done'))).toBe(false);
  expect(isUnfinished(steps((at) => (at === 3 ? 'failed' : 'done')))).toBe(true);
  const skipped = steps((at) => (at === 5 ? 'skipped' : 'done'));
  expect(isUnfinished(skipped)).toBe(false);
  expect(isUnfinished(skipped.map((step) => ({ ...step, detail: 'No sudo.' })))).toBe(true);
});

test('what happens now is said with how far it is', () => {
  expect(stepWord(t, { setup: [] })).toBe(t('deck.box.settingUp'));
  const now = stepWord(t, {
    setup: steps((at) => (at < 3 ? 'done' : at === 3 ? 'doing' : 'todo')),
  });
  expect(now).toContain('4');
  expect(now).toContain('7');
});

test('every step has a name', () => {
  const names = IDS.map((id) => stepName(t, id));
  expect(new Set(names).size).toBe(IDS.length);
  expect(names.join()).not.toContain('⟦');
});
