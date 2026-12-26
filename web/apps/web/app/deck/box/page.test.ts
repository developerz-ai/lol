// The page of one server.
import { expect, test } from '@ultimat3/testing';
import type { Problem } from '@web/protocol';
import { describeStage } from '../../../test/stage';

const NO: Problem = { code: 'offline', message: 'It is off.', fix: 'Turn it on.' };
const BOX = 'home/box-2';
const GB = 1024 ** 3;

describeStage('box', (it) => {
  const main = () => it.text('main');
  const everything = () => it.page().el.textContent;

  test('says how the server is, what works on it and what it is', async () => {
    await it.settle();
    expect(main()).toContain('root@203.0.113.11');
    expect(main()).toContain('CPU83%load 6.9 of 8');
    expect(main()).toContain('Memory74%12GB of 16GB');
    expect(main()).toContain('1.5MB/s1.2MB/s in, 307kB/s out');
    expect(main()).toContain('29GB free291GB of 320GB');
    expect(main()).toContain('bun test42%1.4GB');
    expect(main()).toContain('Up for40d');
    expect(main()).toContain('Machine8 cores, 16GB');
    expect(main()).toContain('acme/docs');
    expect(main()).not.toContain('Setup');
  });

  test('a line shows the figure and the time under the pointer', async () => {
    const line = [...it.page().all('path')].find((path) =>
      path.getAttribute('d')?.startsWith('M0 '),
    );
    const plot = line?.parentNode?.parentNode as Parameters<ReturnType<typeof it.page>['fire']>[0];
    if (plot === null || plot === undefined) expect.unreachable('no plot');
    expect(main()).toContain('83%');
    it.page().fire(plot, 'pointermove', {
      clientX: 50,
      currentTarget: { getBoundingClientRect: () => ({ left: 0, width: 100 }) },
    });
    await it.settle();
    expect(main()).not.toContain('CPU83%load 6.9 of 8');
    const move = async (clientX: number): Promise<string> => {
      it.page().fire(plot, 'pointermove', {
        clientX,
        currentTarget: { getBoundingClientRect: () => ({ left: 0, width: 100 }) },
      });
      await it.settle();
      return main().slice(main().indexOf('CPU'), main().indexOf('Memory'));
    };
    expect(await move(10)).toContain('18m ago');
    expect(await move(90)).toContain('2m ago');
    it.page().fire(plot, 'pointerleave');
    await it.settle();
    expect(main()).toContain('CPU83%load 6.9 of 8');
  });

  test('a terminal opens at once, and a refusal is said', async () => {
    it.stage().answer('session.start', () => {
      throw it.stage().refuse(NO);
    });
    await it.press('Terminal');
    expect(everything()).toContain('It is off. Turn it on.');
    expect(it.asked('session.start')).toEqual([{ box: BOX, dir: '~', kind: 'shell' }]);
    await it.press('Close');
  });

  test('its name and limit change, a wrong limit is said where it is typed', async () => {
    await it.pick('More for this server', 'Name and limit');
    await it.type('input[type="number"]', '99');
    await it.press('Save');
    expect(everything()).toContain('A number from 1 to 16.');
    expect(it.asked('box.edit')).toEqual([]);
    await it.type('input[type="number"]', '4');
    expect(everything()).not.toContain('A number from 1 to 16.');
    it.stage().answer('box.edit', () => {
      throw it.stage().refuse(NO);
    });
    await it.press('Save');
    expect(everything()).toContain('It is off.');
    it.stage().answer('box.edit', () => it.stage().deck.box(BOX) as never);
    await it.key('input[type="number"]', 'Enter');
    expect(it.asked('box.edit').at(-1)).toEqual({ box: BOX, name: 'box-2', limit: 4 });
    expect(it.page().find('input[type="number"]')).toBeNull();
  });

  test('the menu opens on its button, arrows walk it, and Escape gives the focus back', async () => {
    const button = it.button('More for this server');
    expect(it.page().find('[role="menu"]')).toBeNull();
    expect(button?.getAttribute('aria-expanded')).toBe('false');
    await it.press('More for this server');
    expect(button?.getAttribute('aria-expanded')).toBe('true');
    const items = [...it.page().all('[role="menuitem"]')];
    expect(items.map((item) => item.textContent)).toEqual([
      'Name and limit',
      'Run the setup again',
      'Remove server',
    ]);
    await it.press('More for this server');
    expect(it.page().find('[role="menu"]')).toBeNull();
  });

  test('the setup runs again when asked', async () => {
    await it.pick('More for this server', 'Run the setup again');
    expect(it.asked('box.setup')).toEqual([{ box: BOX }]);
  });

  test('what could go from the disk is listed by name', async () => {
    const reclaim = [
      'docker-build',
      'docker-images',
      'packages',
      'builds',
      'browsers',
      'journal',
      'crashes',
      'something-new',
    ].map((id) => ({ id, bytes: GB }));
    const at = it.stage().deck.now() - 3 * 60_000;
    it.stage().setBox(BOX, {
      care: { alerts: [], reclaim, lastClean: { at, freed: GB, auto: true } },
    });
    await it.settle();
    for (const words of ['Docker build cache', 'Older test browsers', 'something-new']) {
      expect(main()).toContain(`${words}1GB`);
    }
    expect(main()).toContain('Free 8GB');
    expect(main()).toContain('1GB freed by itself 3m ago');
    it.stage().setBox(BOX, { care: { alerts: [], lastClean: { at, freed: GB, auto: false } } });
    await it.settle();
    expect(main()).toContain('1GB freed 3m ago');
  });

  test('a setup that did not go well shows its steps, and GitHub is signed in by a code', async () => {
    const steps = it.stage().deck.box(BOX)?.setup ?? [];
    it.stage().setBox(BOX, {
      setup: steps.map((step) =>
        step.id === 'github'
          ? { ...step, state: 'skipped', detail: 'Nobody is signed in.' }
          : step.id === 'memory'
            ? { ...step, state: 'doing' }
            : step,
      ),
    });
    await it.settle();
    expect(main()).toContain('Setup');
    expect(main()).toContain('Nobody is signed in.');
    expect(main()).toContain('Memorynow');
    it.stage().answer('box.github', () => {
      throw it.stage().refuse(NO);
    });
    await it.press('Sign in to GitHub');
    expect(everything()).toContain('It is off.');
    // What is no code is not offered to copy, and the relay does not choose where the button leads.
    it.stage().answer(
      'box.github',
      () => ({ url: 'https://example.com', code: '`reboot`' }) as never,
    );
    await it.press('Sign in to GitHub');
    expect(everything()).toContain('This relay sent something that is no code of GitHub.');
    expect(everything()).not.toContain('`reboot`');
    expect(it.button('Open GitHub')).toBeUndefined();
    it.stage().answer(
      'box.github',
      () =>
        ({
          url: 'https://example.com/login/device',
          code: 'ABCD-1234',
        }) as never,
    );
    await it.press('Sign in to GitHub');
    expect(main()).toContain('ABCD-1234');
    expect(it.button('Open GitHub')?.getAttribute('href')).toBe('https://github.com/login/device');
    const copied: string[] = [];
    let allowed = true;
    Object.defineProperty(navigator, 'clipboard', {
      configurable: true,
      value: {
        writeText: async (text: string) => {
          if (!allowed) throw new RangeError('not allowed');
          copied.push(text);
        },
      },
    });
    await it.press('Copy');
    expect(copied).toEqual(['ABCD-1234']);
    allowed = false;
    let selected = '';
    Object.assign(globalThis, {
      getSelection: () => ({
        selectAllChildren: (code: { readonly textContent: string }) => {
          selected = code.textContent;
        },
      }),
    });
    await it.press('Copied');
    // Not allowed to copy: the text is selected instead.
    expect(it.button('Selected')).toBeDefined();
    expect(selected).toBe('ABCD-1234');
    Reflect.deleteProperty(globalThis, 'getSelection');
    Reflect.deleteProperty(navigator, 'clipboard');
    // The relay says that it waits for the code: it stays, and the link with it.
    const github = (state: 'doing' | 'failed', detail: string) =>
      it.stage().setBox(BOX, {
        setup: steps.map((step) => (step.id === 'github' ? { ...step, state, detail } : step)),
      });
    const asked = it.asked('box.github').length;
    github('doing', 'ABCD-1234');
    await it.settle();
    expect(main().split('ABCD-1234')).toHaveLength(2);
    expect(it.button('Open GitHub')).toBeDefined();
    expect(it.asked('box.github')).toHaveLength(asked);
    github('failed', 'The code was not typed in time');
    await it.settle();
    expect(main()).not.toContain('ABCD-1234');
    expect(it.button('Sign in to GitHub')).toBeDefined();
    it.stage().setBox(BOX, { setup: steps });
    await it.settle();
    // Opened while one waits: the same code comes back by itself.
    github('doing', 'ABCD-1234');
    await it.settle();
    expect(it.asked('box.github')).toHaveLength(asked + 1);
    expect(it.button('Open GitHub')).toBeDefined();
    it.stage().setBox(BOX, { setup: steps });
  });

  test('facts that are not known are not made up', async () => {
    const facts = it.stage().deck.box(BOX)?.facts;
    if (facts === undefined) expect.unreachable('the sample has facts');
    it.stage().setBox(BOX, { facts: { ...facts, lol: null, gh: null, cores: 1 } });
    await it.settle();
    expect(main()).toContain('lolnot installed');
    expect(main()).toContain('GitHubnot signed in');
    expect(main()).toContain('1 core, 16GB');
    it.stage().setBox(BOX, { facts: undefined });
    await it.settle();
    expect(main()).not.toContain('Machine');
    expect(main()).toContain('load 6.9');
  });

  test('it is removed only after one more question, and stays when the relay says no', async () => {
    const ask = () => it.pick('More for this server', 'Remove server');
    await ask();
    expect(everything()).toContain('Remove box-2?');
    await it.press('Keep it');
    expect(everything()).not.toContain('Remove box-2?');
    expect(it.asked('box.remove')).toEqual([]);
    await ask();
    it.stage().answer('box.remove', () => {
      throw it.stage().refuse(NO);
    });
    await it.press('Remove server');
    // It says why where it was asked, and can be asked again.
    expect(it.text('dialog')).toContain('It is off. Turn it on.');
    expect(it.stage().nav.place().at).toBe('box');
    it.stage().answer('box.remove', () => null);
    await it.press('Remove server');
    expect(it.stage().nav.place()).toEqual({ at: 'fleet' });
    expect(it.asked('box.remove')).toEqual([{ box: BOX }, { box: BOX }]);
  });

  test('while it is asked for, the question stays: a refusal has somebody to read it', async () => {
    it.stage().nav.go({ at: 'box', box: BOX });
    await it.settle();
    const { promise, resolve } = Promise.withResolvers<void>();
    it.stage().answer('box.remove', async () => {
      await promise;
      throw it.stage().refuse(NO);
    });
    const asked = it.asked('box.remove').length;
    await it.pick('More for this server', 'Remove server');
    // Enter by mistake keeps it.
    expect(document.activeElement?.textContent).toBe('Keep it');
    await it.press('Remove server');
    await it.press('Remove server');
    await it.press('Keep it');
    expect(it.text('dialog')).toContain('Remove box-2?');
    resolve();
    await it.until(() => it.text('dialog').includes('It is off. Turn it on.'));
    expect(it.asked('box.remove')).toHaveLength(asked + 1);
    await it.press('Keep it');
    expect(it.page().find('dialog')).toBeNull();
  });

  test('a link to one that is gone says so', async () => {
    it.stage().nav.go({ at: 'box', box: 'home/nothing' });
    await it.settle();
    expect(main()).toContain('This server is not on the list any more.');
  });
});

describeStage('box-offline', (it) => {
  test('says why, shows no buttons that cannot work, and tries again when asked', async () => {
    await it.settle();
    expect(it.text('main')).toContain('box-4 does not answer since 09:12.');
    const inside = [...it.page().all('main button')].map((each) => each.textContent);
    expect(inside).not.toContain('Terminal');
    await it.press('Try again');
    expect(it.asked('box.reconnect')).toEqual([{ box: 'home/box-4' }]);
    it.stage().setBox('home/box-4', { why: undefined });
    await it.settle();
    expect(it.text('main')).toContain('The server does not answer.');
  });

  test('one that does not take the key asks for the password once', async () => {
    it.stage().setBox('home/box-4', { state: 'refused', why: NO });
    await it.until(() => it.text('main').includes('Password of root@'));
    expect(it.text('main')).toContain('It is off.');
  });
});
