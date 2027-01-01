// The script with the menus, dialogs and notices does not come: no network, or a newer deck has
// taken its place on the server.
import { spyOn } from 'bun:test';
import { afterAll, beforeAll, expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const NO_LOAD = 'This part of the page did not load.';

const lolOver = async () => {
  throw new TypeError('Failed to fetch');
};

/** A page that is online, and how often it has loaded itself anew. */
const online = () => {
  const kept = new Map<string, string>();
  const page = { reloads: 0, fields: [] as readonly object[] };
  /** For the tests it is called among. */
  const hold = (): void => {
    beforeAll(() => {
      Object.defineProperty(navigator, 'onLine', { value: true, configurable: true });
      // The small document of a test lists nothing.
      Object.assign(document, { querySelectorAll: () => page.fields });
    });
    afterAll(() => {
      Reflect.deleteProperty(navigator, 'onLine');
    });
  };
  const globals = {
    lolOver,
    location: {
      href: 'https://lol.example.com/deck',
      reload: () => {
        page.reloads += 1;
      },
    },
    sessionStorage: {
      getItem: (key: string) => kept.get(key) ?? null,
      setItem: (key: string, value: string) => void kept.set(key, value),
    },
  };
  return { page, hold, globals };
};

const free = online();
describeStage(
  'box',
  (it) => {
    free.hold();
    test('a sheet of a release that is gone: the page loads itself anew, and opens it then', async () => {
      const console = spyOn(globalThis, 'reportError').mockImplementation(() => undefined);
      it.stage().nav.open({ name: 'keys' });
      await it.until(() => free.page.reloads > 0);
      await it.settle();
      console.mockRestore();
      expect(free.page.reloads).toBe(1);
      expect(it.stage().nav.sheet()).toEqual({ name: 'keys' });
      expect(it.page().find('p[role="alert"]')).toBeNull();
    });
  },
  { globals: free.globals },
);

const written = online();
describeStage(
  'box',
  (it) => {
    written.hold();
    test('over something that is written it does not, and the notice has the button for it', async () => {
      written.page.fields = [{ value: 'sk-', type: 'text', getAttribute: () => null }];
      await it.press('More for this server');
      await it.until(() => it.text('p[role="alert"]').includes(NO_LOAD));
      expect(written.page.reloads).toBe(0);
      await it.press('Load again');
      expect(written.page.reloads).toBe(1);
    });
  },
  { globals: written.globals },
);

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
  { globals: { lolOver } },
);
