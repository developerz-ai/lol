// The sheet a task starts from, as a browser runs it, over a made-up fleet.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const WHAT = 'dialog textarea';
const SEARCH = 'dialog input[type="search"]';
const BOX_3 = 'home/box-3-with-a-name-that-is-much-too-long';

describeStage('start', (it) => {
  const again = async (): Promise<void> => {
    it.stage().nav.go({ at: 'fleet' });
    it.stage().nav.open({ name: 'start' });
    await it.until(() => it.page().find('dialog') !== null);
    await it.settle();
  };

  test('says what is chosen already: the freest server, its newest folder, the usual model', async () => {
    await it.until(() => it.text('dialog').includes('acme/web'));
    expect(it.page().find('dialog select')?.value).toBe(BOX_3);
    expect(it.text('dialog')).toContain('1 task works · cpu 3% · mem 12%');
    expect(it.text('dialog')).toContain('Model: glm-5.4');
    // A server that is away is not offered.
    expect(it.text('dialog')).not.toContain('box-4');
  });

  test('what a relay says every second changes no choice, and asks no server again', async () => {
    const chosen = () => it.text('dialog button[aria-expanded="false"]');
    await it.press('acme/web');
    await it.press('Do it in several folders');
    await it.press('acme/infra');
    await it.press('acme/web, acme/infra');
    expect(chosen()).toContain('acme/web, acme/infra');
    const asked = it.asked('box.dirs').length;
    for (const tokens of [1, 2, 3]) {
      it.stage().set('home/1', { tokens });
      await it.settle();
    }
    expect(it.asked('box.dirs')).toHaveLength(asked);
    expect(chosen()).toContain('acme/web, acme/infra');
    await again();
    await it.until(() => it.text('dialog').includes('acme/web'));
  });

  test('nothing starts without words', async () => {
    expect(it.button('Start')?.hasAttribute('disabled')).toBe(true);
    await it.key(WHAT, 'Enter');
    expect(it.asked('session.start')).toEqual([]);
  });

  test('a refusal stays in the sheet, with what was typed', async () => {
    it.stage().answer('session.start', () => {
      throw it.stage().refuse({ code: 'no_lol', message: 'lol is not there.', fix: 'Set it up.' });
    });
    await it.type(WHAT, 'dark mode');
    await it.press('Start');
    expect(it.text('dialog')).toContain('lol is not there.');
    expect(it.text('dialog')).toContain('Set it up.');
    expect(it.kept.get('lol.draft.new')).toContain('dark mode');
  });

  test('a full server says so, and another one is a tap away', async () => {
    await it.type(WHAT, 'dark mode');
    const select = it.page().find('dialog select');
    if (select !== null) select.value = 'home/box-2';
    it.page().fire(select, 'change');
    await it.until(() => it.text('dialog').includes('acme/docs'));
    expect(it.text('dialog')).toContain('The task waits for a place on box-2.');
    expect(it.button('Put in line')).toBeDefined();
    await it.press('Start on box-3');
    await it.until(() => it.text('dialog').includes('acme/web'));
    expect(it.page().find('dialog select')?.value).toBe(BOX_3);
  });

  test('a folder chosen by hand goes along to a server that lacks it', async () => {
    const pick = async (box: string): Promise<void> => {
      const select = it.page().find('dialog select');
      if (select !== null) select.value = box;
      it.page().fire(select, 'change');
      await it.settle();
    };
    await it.press('acme/web');
    await it.press('acme/infra');
    await pick('home/box-2');
    expect(it.text('dialog')).toContain('acme/infrais cloned first');
    await pick('home/box-1');
    expect(it.text('dialog button[aria-expanded="false"]')).toBe('acme/inframain');
    await pick(BOX_3);
  });

  test('a repo that is not there is cloned, with another model, and is the choice next time', async () => {
    await it.press('acme/infra');
    await it.type(SEARCH, 'nothing here');
    expect(it.text('dialog')).toContain('No folder is called that.');
    await it.type(SEARCH, 'https://github.com/acme/refunds');
    await it.press('Clone acme/refunds');
    expect(it.text('dialog')).toContain('acme/refunds');
    await it.press('Model: glm-5.4');
    const models = it.page().all('dialog select').at(-1);
    expect(models?.textContent).toContain('Claude Opus 5.5');
    if (models !== undefined) models.value = 'openrouter/anthropic/claude-opus-5.5';
    it.page().fire(models, 'change');
    await it.settle();
    const made = it.stage().deck.session('home/1');
    it.stage().answer('session.start', () => made as never);
    expect(await it.key(WHAT, 'Enter')).toBe(true);
    expect(it.asked('box.clone')).toEqual([{ box: BOX_3, repo: 'acme/refunds' }]);
    expect(it.asked('session.start').at(-1)).toEqual({
      box: BOX_3,
      dir: '/home/me/workspace/acme/refunds',
      kind: 'lol',
      line: '/goal dark mode',
      model: 'openrouter/anthropic/claude-opus-5.5',
    });
    await it.arrives({ at: 'session', session: 'home/1' });
    expect(it.kept.get('lol.start')).toContain('acme/refunds');
    expect(it.kept.has('lol.draft.new')).toBe(false);
  });

  test('the same in several folders, one after the other', async () => {
    await again();
    await it.until(() => it.text('dialog').includes('claude-opus-5.5'));
    await it.type(WHAT, 'node 26');
    await it.press('Message');
    it.page().fire(it.page().find('dialog button[aria-expanded="false"]'), 'click');
    await it.settle();
    await it.type(SEARCH, 'infra');
    await it.key(SEARCH, 'Enter');
    expect(it.text('dialog button[aria-expanded="false"]')).toContain('acme/infra');
    it.page().fire(it.page().find('dialog button[aria-expanded="false"]'), 'click');
    await it.settle();
    await it.press('Do it in several folders');
    await it.press('acme/web');
    expect(it.text('dialog')).toContain('acme/infra, acme/web');
    await it.press('These are all');
    const before = it.asked('session.start').length;
    await it.press('Start 2 tasks');
    const asked = it.asked('session.start').slice(before) as readonly {
      dir: string;
      line: string;
    }[];
    expect(asked.map(({ dir }) => dir.split('/').at(-1))).toEqual(['infra', 'web']);
    expect(asked[0]?.line).toBe('node 26');
    await it.arrives({ at: 'box', box: BOX_3 });
    expect(it.text()).toContain('2 tasks started.');
  });

  test('a terminal needs no words', async () => {
    await again();
    await it.press('Terminal');
    expect(it.page().find(WHAT)).toBeNull();
    await it.press('Open a terminal');
    expect(it.asked('session.start').at(-1)).toMatchObject({ kind: 'shell' });
    expect(it.asked('session.start').at(-1)).not.toHaveProperty('line');
  });

  test('a server that does not say its folders says why, and still opens a terminal at home', async () => {
    it.stage().answer('box.dirs', () => {
      throw it.stage().refuse({ code: 'offline', message: 'It went away.' });
    });
    await again();
    await it.until(() => it.text('dialog').includes('It went away.'));
    expect(it.button('Start')?.hasAttribute('disabled')).toBe(true);
    await it.press('Terminal');
    await it.press('Open a terminal');
    expect(it.asked('session.start').at(-1)).toMatchObject({ kind: 'shell', dir: '~' });
  });

  test('opened from a server that is away, it says why nothing starts there', async () => {
    it.stage().nav.go({ at: 'fleet' });
    it.stage().nav.open({ name: 'start', box: 'home/box-4' });
    await it.until(() => it.text('dialog').includes('box-4 does not answer since 09:12.'));
    expect(it.text('dialog')).toContain('box-4 · offline');
  });

  test('models that cannot be read are told, and the usual one stays', async () => {
    it.stage().answer('provider.models', () => {
      throw it.stage().refuse({ code: 'offline', message: 'No list today.' });
    });
    await again();
    await it.until(() => it.button('Model: ') !== undefined);
    await it.press('Model: ');
    expect(it.text()).toContain('No list today.');
  });

  test('with no server online the first step is one', async () => {
    for (const id of it.stage().deck.boxIds()) it.stage().setBox(id, { state: 'offline' });
    await again();
    expect(it.text('dialog')).toContain('No server is online');
    expect(it.page().find(WHAT) === null).toBe(true);
    expect(it.button('Start') === undefined).toBe(true);
    await it.press('Add a server');
    // Its code is loaded first.
    await it.until(() => it.stage().nav.sheet()?.name === 'add-box');
  });
});

describeStage('start', (it) => {
  test('a task offers to tell this device when it is done, where that is off and can be on', async () => {
    const NAMES = ['Notification', 'PushManager'] as const;
    const before = NAMES.map((name) => Object.getOwnPropertyDescriptor(globalThis, name));
    const worker = Object.getOwnPropertyDescriptor(navigator, 'serviceWorker');
    const { querySelector } = document;
    await it.until(() => it.page().find('dialog') !== null);
    expect(it.text('dialog')).not.toContain('Tell this device');
    for (const name of NAMES) {
      Object.defineProperty(globalThis, name, {
        configurable: true,
        // Functions, as a browser has them.
        value: Object.assign(() => undefined, {
          permission: 'default',
          requestPermission: async () => 'denied',
        }),
      });
    }
    Object.defineProperty(navigator, 'serviceWorker', {
      configurable: true,
      value: { ready: Promise.resolve({}), getRegistration: async () => ({ pushManager: {} }) },
    });
    // The hub's key for messages stands in the page.
    document.querySelector = (() => ({ getAttribute: () => 'AAAA' })) as never;
    try {
      it.stage().nav.close();
      await it.settle();
      it.stage().nav.open({ name: 'start' });
      await it.until(() => it.text('dialog').includes('Tell this device when a task needs you'));
      await it.press('Tell this device when a task needs you');
      // It was refused: why, and what to do, stays to be read.
      await it.until(() => it.text('dialog').includes('This browser refuses notifications'));
      await it.press('Terminal');
      expect(it.text('dialog')).not.toContain('Tell this device');
    } finally {
      document.querySelector = querySelector;
      for (const [i, name] of NAMES.entries()) {
        const was = before[i];
        if (was === undefined) Reflect.deleteProperty(globalThis, name);
        else Object.defineProperty(globalThis, name, was);
      }
      if (worker === undefined) Reflect.deleteProperty(navigator, 'serviceWorker');
      else Object.defineProperty(navigator, 'serviceWorker', worker);
    }
  });
});
