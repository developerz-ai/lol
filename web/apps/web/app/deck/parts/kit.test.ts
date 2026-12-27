import { expect, test } from 'bun:test';
import { renderView } from '@ultimat3/testing';
import { CopyButton } from '@ultimat3/ui';
import { deckStrings } from '@web/i18n/deck';
import { kitWords } from './kit';
import { translatorOf } from './translator';

const words = kitWords(translatorOf(deckStrings));

test('a server that has loaded this file still draws the kit’s parts itself', async () => {
  // With the browser's Solid in its place this throws: nobody owns what is drawn here.
  const view = await renderView(CopyButton, { value: 'curl', label: 'Copy' });
  expect(view.html).toContain('aria-label="Copy"');
});

test('the kit speaks as the deck does, and what nobody gave it words for is loud', () => {
  expect(words('ui.close')).toBe('Close');
  expect(words('ui.cancel')).toBe('Keep it');
  expect(words('ui.gauge.of')).toBe('⟦ui.gauge.of⟧');
  expect(words.has('ui.close')).toBe(true);
  expect(words.raw('ui.dismiss')).toBe('Close');
  expect(words.raw('toString')).toBeUndefined();
  const some = { shown: 8, total: 90 };
  for (const key of words.keys()) expect(words(key, some)).not.toContain('⟦');
  expect(words('ui.select.more', some)).toBe('The first 8 of 90: type to find others');
});
