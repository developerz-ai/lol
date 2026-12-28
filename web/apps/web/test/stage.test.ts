// The driver itself, where the tests of the deck lean on it.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from './stage';

describeStage('shells', (it) => {
  test('what is not drawn yet is pressed once it is', async () => {
    it.stage().answer('files.list', ({ dir }) => ({ dir, entries: [], more: false }));
    it.stage().answer('files.changed', () => ({ files: [], more: false }));
    it.stage().nav.go({ at: 'fleet' });
    await it.until(() => it.button('Files') === undefined);
    it.stage().nav.go({ at: 'session', session: 'home/9' });
    // The deck is there already, its page is not.
    expect(it.button('Files')).toBeUndefined();
    await it.press('Files');
    await it.until(() => it.stage().nav.sheet() !== undefined);
    expect(it.stage().nav.sheet()).toMatchObject({ name: 'files', of: 'home/9' });
  });
});
