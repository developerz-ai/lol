// The setup of a server in words.
import type { Box, Step, StepId } from '@web/protocol';
import type { DeckTranslator } from '../parts/text';

export const stepName = (t: DeckTranslator, id: StepId): string => {
  switch (id) {
    case 'connect':
      return t('deck.step.connect');
    case 'system':
      return t('deck.step.system');
    case 'memory':
      return t('deck.step.memory');
    case 'lol':
      return t('deck.step.lol');
    case 'providers':
      return t('deck.step.providers');
    case 'github':
      return t('deck.step.github');
    case 'workspace':
      return t('deck.step.workspace');
  }
};

/** Not all of it went well: worth showing. Skipped with a reason counts, without one it does not. */
export const isUnfinished = (steps: readonly Step[]): boolean =>
  steps.some(
    (step) => step.state !== 'done' && (step.state !== 'skipped' || step.detail !== undefined),
  );

/** `Installs lol, 3 of 7`: what happens now. */
export const stepWord = (t: DeckTranslator, box: Pick<Box, 'setup'>): string => {
  const steps = box.setup;
  const at = steps.findIndex((step) => step.state === 'doing');
  const step = steps[at];
  return step === undefined
    ? t('deck.box.settingUp')
    : t('deck.step.now', { name: stepName(t, step.id), at: at + 1, of: steps.length });
};
