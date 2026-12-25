import { expect, test } from 'bun:test';
import { deckStrings } from '@web/i18n/deck';
import { translatorOf } from '../parts/translator';
import { storeWords } from './words';

test('each refusal of the store is a sentence, with the relay’s name where one is meant', () => {
  const words = storeWords(translatorOf(deckStrings));
  const codes = [
    'unreachable',
    'no_network',
    'interrupted',
    'offline',
    'cancelled',
    'too_large',
    'no_hub',
    'signed_out',
    'bad_address',
    'relays_full',
    'relay_unknown',
  ] as const;
  for (const code of codes) {
    const problem = words(code, { address: 'relay.example.com' });
    expect(problem.code).toBe(code);
    expect(`${problem.message} ${problem.fix ?? ''}`).not.toContain('⟦');
  }
  expect(words('unreachable', { address: 'relay.example.com' }).message).toBe(
    'relay.example.com does not answer.',
  );
});
