// The script with the menus, dialogs and notices does not come: no network, or a newer deck has
// taken its place on the server.
import { spyOn } from 'bun:test';
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const NO_LOAD = 'This part of the page did not load.';

describeStage(
  'box',
  (it) => {
    const said = () => it.text('p[role="alert"]');

    test('what a relay refuses is said all the same', async () => {
      it.stage().answer('session.start', () => {
        throw it.stage().refuse({ code: 'offline', message: 'It is off.', fix: 'Turn it on.' });
      });
      await it.press('Terminal');
      await it.until(() => it.page().find('p[role="alert"]') !== null);
      expect(said()).toBe('It is off. Turn it on.');
    });

    test('a menu says that it did not come, and its button stays', async () => {
      await it.press('More for this server');
      await it.until(() => said().includes(NO_LOAD));
      expect(it.button('More for this server')).toBeDefined();
    });

    test('a sheet is closed again, and what is kept of the relays stays', async () => {
      const console = spyOn(globalThis, 'reportError').mockImplementation(() => undefined);
      it.stage().nav.open({ name: 'keys' });
      await it.until(() => console.mock.calls.length > 0);
      await it.settle();
      expect(console.mock.calls[0]?.[0]).toMatchObject({ code: 'X_LOL_PART_UNLOADED' });
      console.mockRestore();
      expect(it.stage().nav.sheet()).toBeUndefined();
      expect(said()).toContain(NO_LOAD);
      expect(it.asked('distrust')).toEqual([]);
      expect(it.text('main')).toContain('box-2');
    });

    test('a page that needs it says so in its place, and nothing else is lost', async () => {
      const console = spyOn(globalThis, 'reportError').mockImplementation(() => undefined);
      it.stage().nav.go({ at: 'settings', section: 'key' });
      await it.until(() => it.button('Make a new key') !== undefined);
      await it.press('Make a new key');
      await it.until(() => it.text('main').includes(NO_LOAD));
      console.mockRestore();
      expect(it.text('main')).toContain('Check the connection and try again.');
      expect(it.button('Try again')).toBeDefined();
      expect(it.text('aside')).toContain('box-2');
      expect(it.asked('distrust')).toEqual([]);
    });
  },
  {
    globals: {
      lolOver: async () => {
        throw new TypeError('Failed to fetch');
      },
    },
  },
);
