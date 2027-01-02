// The sheet a task starts from, as a browser runs it, over a made-up fleet.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const WHAT = 'dialog textarea';
const SEARCH = 'dialog input[type="search"]';
const NAME_3 = 'box-3-with-a-name-that-is-much-too-long';
const BOX_3 = `home/${NAME_3}`;

describeStage('start', (it) => {
  const again = async (): Promise<void> => {
    it.stage().nav.go({ at: 'fleet' });
    it.stage().nav.open({ name: 'start' });
    await it.until(() => it.page().find('dialog') !== null);
    await it.settle();
  };

  test('says what is chosen already: the freest server, its newest folder, the usual model', async () => {
    await it.until(() => it.text('dialog').includes('acme/web'));
    expect(it.chosen('Server')).toBe(NAME_3);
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

  test('what was chosen stands there also when it is offered no more', async () => {
    it.kept.set('lol.start', JSON.stringify({ model: 'openrouter/acme/gone-1' }));
    await again();
    await it.until(() => it.text('dialog').includes('Model: gone-1'));
    await it.press('Model: gone-1');
    await it.until(() => it.asked('provider.models').length > 0);
    expect(it.chosen('Model')).toBe('openrouter/acme/gone-1');
    const { deck } = it.stage();
    const name = 'box-1';
    const box = deck.boxIds().find((id) => deck.box(id)?.name === name) ?? '';
    await it.choose('Server', name);
    it.stage().setBox(box, { state: 'offline' });
    await it.settle();
    expect(it.chosen('Server')).toBe(name);
    expect(it.button('Start')?.hasAttribute('disabled')).toBe(true);
    it.stage().setBox(box, { state: 'online' });
    it.kept.delete('lol.start');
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
    // How busy each is stands beside its name, and a part of the name finds it.
    await it.choose('Server', 'full', 'x-2');
    expect(it.chosen('Server')).toBe('box-2');
    await it.until(() => it.text('dialog').includes('acme/docs'));
    expect(it.text('dialog')).toContain('The task waits for a place on box-2.');
    expect(it.button('Put in line')).toBeDefined();
    await it.press('Start on box-3');
    await it.until(() => it.text('dialog').includes('acme/web'));
    expect(it.chosen('Server')).toBe(NAME_3);
  });

  test('a folder chosen by hand goes along to a server that lacks it', async () => {
    const pick = (box: string): Promise<void> => it.choose('Server', box);
    await it.press('acme/web');
    await it.press('acme/infra');
    await pick('box-2');
    expect(it.text('dialog')).toContain('acme/infrais cloned first');
    await pick('box-1');
    expect(it.text('dialog button[aria-expanded="false"]')).toBe('acme/inframain');
    await pick(NAME_3);
  });

  test('a repo that is not there is cloned, with another model, and is the choice next time', async () => {
    await it.press('acme/infra');
    await it.type(SEARCH, 'nothing here');
    expect(it.text('dialog')).toContain('No folder is called that.');
    await it.type(SEARCH, 'https://github.com/acme/refunds');
    await it.press('Clone acme/refunds');
    expect(it.text('dialog')).toContain('acme/refunds');
    await it.press('Model: glm-5.4');
    await it.choose('Model', 'Claude Opus 5.5', 'opus');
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
    expect(it.chosen('Server')).toBe('box-4');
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
      // The browser ticked it at the press, and nothing is on.
      const tick = it.page().find('dialog input[role="switch"]');
      expect((tick as { checked?: boolean } | null)?.checked).toBe(false);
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

describeStage('start', (it) => {
  /** The server takes its time with what is started next. */
  const slow = () => {
    let end = (answer: () => unknown): void => void answer;
    it.stage().answer(
      'session.start',
      () =>
        new Promise((done, fail) => {
          end = (answer) => {
            try {
              done(answer() as never);
            } catch (error) {
              fail(error);
            }
          };
        }),
    );
    return (answer: () => unknown) => end(answer);
  };
  const open = async (): Promise<void> => {
    it.stage().nav.open({ name: 'start' });
    await it.until(() => it.page().find(WHAT) !== null);
    await it.until(() => it.text('dialog').includes('acme/web'));
  };
  const words = (): string => (it.page().find(WHAT) as { value?: string } | null)?.value ?? 'none';
  const leaves = async (): Promise<void> => {
    it.stage().nav.close();
    it.stage().nav.go({ at: 'settings' });
    await it.until(() => it.page().find('dialog') === null);
  };
  const place = () => it.stage().nav.place();

  test('what was chosen for the words is kept with them, and a terminal has none', async () => {
    await it.until(() => it.text('dialog').includes('acme/web'));
    const pressed = (name: string) =>
      it.page().find(`dialog input[value="${name}"]`) as { checked?: boolean } | null;
    await it.press('Message');
    await it.type(WHAT, 'what does it do?');
    await it.press('Terminal');
    it.stage().nav.close();
    await it.settle();
    await open();
    expect([words(), pressed('message')?.checked]).toEqual(['what does it do?', true]);
    await it.press('Goal');
    it.stage().nav.close();
    await it.settle();
    await open();
    expect(pressed('goal')?.checked).toBe(true);
    await it.type(WHAT, '');
    expect(it.kept.has('lol.draft.new')).toBe(false);
  });

  test('who went on stays there, and a notice leads to what was started', async () => {
    const answer = slow();
    await it.type(WHAT, 'dark mode');
    await it.press('Start');
    await leaves();
    answer(() => it.stage().deck.session('home/1'));
    await it.until(() => it.text().includes('The task in acme/web has started.'));
    expect(place()).toEqual({ at: 'settings' });
    expect(it.kept.has('lol.draft.new')).toBe(false);
    await it.press('Open it');
    await it.arrives({ at: 'session', session: 'home/1' });
  });

  test('what is written meanwhile, in the sheet opened again, stays', async () => {
    const answer = slow();
    await open();
    await it.type(WHAT, 'dark mode');
    await it.press('Start');
    it.stage().nav.close();
    await it.until(() => it.page().find('dialog') === null);
    await open();
    await it.type(WHAT, 'and the refunds');
    answer(() => it.stage().deck.session('home/2'));
    await it.settle();
    expect(words()).toBe('and the refunds');
    expect(it.kept.get('lol.draft.new')).toContain('and the refunds');
    expect(place()).toEqual({ at: 'session', session: 'home/1' });
  });

  test('a refusal that comes when the sheet is gone is told, and the words are kept', async () => {
    const answer = slow();
    await it.press('Start');
    await leaves();
    answer(() => {
      throw it.stage().refuse({ code: 'offline', message: 'box-3 went away.' });
    });
    await it.until(() => it.text().includes('box-3 went away.'));
    expect(it.kept.get('lol.draft.new')).toContain('and the refunds');
  });

  test('one that waits for its turn, and a terminal, are told as what they are', async () => {
    for (const [session, shell, says] of [
      ['home/5', false, 'The task waits for a place on box-3'],
      ['home/6', true, 'The terminal in acme/web is open.'],
    ] as const) {
      await open();
      const answer = slow();
      if (shell) await it.press('Terminal');
      await it.press(shell ? 'Open a terminal' : 'Start');
      await leaves();
      answer(() => it.stage().deck.session(session));
      await it.until(() => it.text().includes(says));
      expect(place()).toEqual({ at: 'settings' });
      // Three are shown at a time: the next waits for one to go.
      await it.press('Close');
    }
  });

  test('a terminal takes the words of no task with it, and leaves their draft alone', async () => {
    await open();
    await it.type(WHAT, 'the refunds');
    const draft = it.kept.get('lol.draft.new');
    it.stage().answer('session.start', it.stage().usual('session.start'));
    await it.press('Terminal');
    await it.press('Open a terminal');
    await it.until(() => it.page().find('dialog') === null);
    expect(it.asked('session.start').at(-1)).toMatchObject({ kind: 'shell' });
    expect(it.asked('session.start').at(-1)).not.toHaveProperty('line');
    expect(draft).toContain('the refunds');
    expect(it.kept.get('lol.draft.new')).toBe(draft ?? 'none');
  });

  test('the same words, meant in another way since, are not those that were started', async () => {
    const answer = slow();
    await open();
    await it.type(WHAT, 'what does it do?');
    await it.press('Start');
    it.stage().nav.close();
    await it.until(() => it.page().find('dialog') === null);
    await open();
    await it.press('Message');
    answer(() => it.stage().deck.session('home/2'));
    await it.settle();
    expect(it.kept.get('lol.draft.new')).toBe('{"text":"what does it do?","as":"message"}');
    await leaves();
  });

  test('what was pressed is what starts, whatever is chosen while its folder is cloned', async () => {
    let cloned = (): void => undefined;
    const clone = it.stage().usual('box.clone');
    it.stage().answer('session.start', it.stage().usual('session.start'));
    it.stage().answer(
      'box.clone',
      (input, at) =>
        new Promise((done) => {
          cloned = () => done(clone(input, at));
        }),
    );
    await open();
    await it.press('Goal');
    await it.type(WHAT, 'the refunds');
    await it.press('acme/web');
    await it.type(SEARCH, 'acme/refunds');
    await it.press('Clone acme/refunds');
    await it.press('Model: ');
    await it.choose('Model', 'Claude Opus 5.5', 'opus');
    await it.press('Start');
    await it.choose('Model', 'GLM 5.4', 'glm');
    await it.press('Terminal');
    cloned();
    await it.until(() => it.page().find('dialog') === null);
    expect(it.asked('session.start').at(-1)).toMatchObject({
      ...{ kind: 'lol', line: '/goal the refunds', model: 'openrouter/anthropic/claude-opus-5.5' },
    });
    expect(it.kept.has('lol.draft.new')).toBe(false);
  });
});
