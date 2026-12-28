// The sidebar as somebody with a mouse and somebody with a keyboard use it: what it says, what it
// folds, and that a task or a terminal is one press away from everywhere.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';
import { ROOMY } from '../parts/media';

const TASK = 'home/1';

describeStage(
  'task-works',
  (it) => {
    const rows = () =>
      [...it.page().all('aside nav a[data-row]')].map((row) => row.textContent.trim());
    const lit = () =>
      [...it.page().all('aside nav a[data-row]')]
        .filter((row) => row.getAttribute('aria-current') === 'page')
        .map((row) => row.getAttribute('href'));
    const row = (href: string) => `aside nav a[href="${href}"]`;
    const focused = () =>
      (document.activeElement as unknown as { getAttribute(name: string): string }).getAttribute(
        'href',
      );

    test('what waits is on top with its server, then each server with what is on it', async () => {
      await it.until(() => rows().length > 8);
      expect(rows()[0]).toContain('Servers');
      // What it does, and under it the folder and the server.
      expect(rows()[1]).toMatch(/^The docs get a site .* acme\/docs box-2$/);
      expect(it.page().all('aside nav h2')[0]?.textContent).toBe('Waits for you');
      const shown = rows().join('\n');
      expect(shown).toMatch(/box-1 203\.0\.113\.10\nThe cart.*57% acme\/shop\nterminal acme\/shop/);
      // A terminal is called by what runs in it, with its folder under that.
      expect(shown).toMatch(/htop ~/);
      // Whatever is cut stands in full where one points at it.
      it.stage().set('home/9', { goal: 'my-tmux' });
      await it.settle();
      const titles = it
        .page()
        .all('aside nav a[title]')
        .map((each) => each.getAttribute('title'));
      expect(titles).toContain('my-tmux\nhtop\n/home/me');
      expect(titles).toContain(
        'invoices as PDF\n/home/me/workspace/acme/billing-and-subscriptions-service',
      );
      it.stage().set('home/9', { goal: null });
      await it.settle();
      // No numbers of a server that is well, a word for one that is not.
      expect(shown).not.toContain('cpu');
      expect(shown).toMatch(/box-4.*(offline|away)/);
    });

    test('a lol in a terminal says how it goes there, and waits for a person as a task does', async () => {
      it.stage().set('home/9', { runs: 'lol', state: 'working' });
      await it.settle();
      const row = () => rows().find((words) => /^lol .*~/.test(words));
      expect(row()).toContain('works');
      const waited = it.stage().deck.needs().length;
      it.stage().set('home/9', { state: 'done', unseen: true });
      await it.settle();
      expect(it.stage().deck.needs()).toHaveLength(waited + 1);
      expect(row()).toContain('done');
      it.stage().set('home/9', { runs: 'htop', state: 'idle', unseen: false });
      await it.settle();
      expect(rows().join('\n')).toMatch(/htop ~/);
    });

    test('a server folds to its row, says what it hides, and keeps the one in view', async () => {
      expect(lit()).toEqual(['#/session/home/1']);
      await it.press('Fold box-1');
      const at = rows().findIndex((words) => words.startsWith('box-1'));
      expect(rows()[at]).toContain('1 runs');
      expect(rows()[at + 1]).toContain('acme/shop');
      expect(rows()[at + 2]).toMatch(/^box-2/);
      // A program in a terminal is something that goes on as well as a task is.
      await it.press('Fold box-2');
      expect(rows()[at + 2]).toContain('2 run');
      await it.press('Unfold box-2');
      expect(lit()).toEqual(['#/session/home/1']);
      expect(JSON.parse(it.kept.get('lol.side') ?? '').shut).toEqual(['home/box-1']);
      it.stage().nav.go({ at: 'box', box: 'home/box-2' });
      await it.until(() => lit().join() === '#/box/home/box-2');
      expect(rows()[at + 1]).toMatch(/^box-2/);
      expect(it.button('Unfold box-1')?.getAttribute('aria-expanded')).toBe('false');
      await it.press('Unfold box-1');
      it.stage().nav.go({ at: 'session', session: TASK });
      await it.until(() => lit().join() === '#/session/home/1');
    });

    test('up and down walk the rows, left and right fold', async () => {
      const server = row('#/box/home/box-1');
      expect(await it.key(row('#/'), 'ArrowUp')).toBe(false);
      expect(await it.key(server, 'End')).toBe(true);
      expect(focused()).toBe('#/box/home/box-4');
      expect(await it.key(server, 'Home')).toBe(true);
      expect(focused()).toBe('#/');
      await it.key(server, 'ArrowDown');
      expect(focused()).toBe('#/session/home/1');
      // From a row that goes away to the server it belongs to.
      await it.key(row('#/session/home/1'), 'ArrowLeft');
      expect(focused()).toBe('#/box/home/box-1');
      expect(it.button('Unfold box-1')).toBeDefined();
      expect(await it.key(server, 'ArrowRight')).toBe(true);
      expect(it.button('Fold box-1')).toBeDefined();
      // Alt and an arrow belong to the browser.
      expect(await it.key(server, 'ArrowLeft', { altKey: true })).toBe(false);
    });

    test('the list goes to the row in view once, and not again while its task works', async () => {
      let moved = 0;
      for (const each of it.page().all('aside nav a[data-row]')) {
        Object.assign(each, {
          scrollIntoView: () => {
            moved += 1;
          },
        });
      }
      for (const percent of [58, 59, 60]) {
        it.stage().set(TASK, { percent });
        await it.settle();
      }
      expect(moved).toBe(0);
      it.stage().nav.go({ at: 'session', session: 'home/3' });
      await it.until(() => lit().join() === '#/session/home/3');
      expect(moved).toBe(1);
      it.stage().nav.go({ at: 'session', session: TASK });
      await it.until(() => lit().join() === '#/session/home/1');
    });

    test('the terminal picker opens from a task without starting anything', async () => {
      await it.press('New terminal on which server?');
      await it.until(() => it.stage().nav.sheet() !== undefined);
      expect(it.stage().nav.sheet()).toEqual({ name: 'switch', pick: 'terminal' });
      expect(it.asked('session.start')).toEqual([]);
      it.stage().nav.close();
      await it.settle();
    });

    test('a terminal closes from its row, at its prompt at once', async () => {
      it.stage().set('home/9', { runs: null, name: 'notes' });
      await it.settle();
      await it.press('Close notes');
      expect(it.asked('session.close')).toEqual([{ session: 'home/9' }]);
      expect(rows().join()).not.toContain('notes');
      expect(it.stage().nav.place()).toEqual({ at: 'session', session: TASK });
      // Tasks are closed on their page, where it says what is lost.
      const crosses = [...it.page().all('aside nav button')].filter((button) =>
        button.getAttribute('aria-label')?.startsWith('Close '),
      );
      expect(crosses).toHaveLength(it.stage().deck.beside(TASK).length);
    });

    test('where something runs its row asks first', async () => {
      const [shell = ''] = it.stage().deck.beside(TASK);
      it.stage().set(shell, { runs: 'vim' });
      await it.settle();
      await it.press('Close vim');
      await it.until(() => it.page().find('dialog') !== null);
      expect(it.text('dialog')).toContain('Close vim?');
      await it.press('Keep it');
      expect(it.asked('session.close')).toHaveLength(1);
      // A refusal is told where one said yes, and that stays open.
      it.stage().answer('session.close', () => {
        throw it.stage().refuse({ code: 'offline', message: 'box-1 does not answer.' });
      });
      await it.press('Close vim');
      await it.until(() => it.page().find('dialog') !== null);
      await it.press('Close the terminal');
      expect(it.text('dialog')).toContain('box-1 does not answer.');
      expect(rows().join()).toContain('vim');
      await it.press('Keep it');
      it.stage().answer('session.close', it.stage().usual('session.close'));
    });

    test('each server starts a task or a terminal on itself, whatever is in view', async () => {
      await it.press('New task on box-2');
      await it.until(() => it.stage().nav.sheet() !== undefined);
      expect(it.stage().nav.sheet()).toMatchObject({ name: 'start', box: 'home/box-2' });
      it.stage().nav.close();
      await it.settle();
      await it.press('New terminal on box-2');
      expect(it.asked('session.start')).toEqual([{ box: 'home/box-2', dir: '~', kind: 'shell' }]);
      await it.until(() => {
        const place = it.stage().nav.place();
        return place.at === 'session' && place.session !== TASK;
      });
      // One that does not answer offers nothing that cannot work.
      expect(it.button('New terminal on box-4')).toBeUndefined();
    });

    test('one that cannot start leaves everything where it was', async () => {
      it.stage().nav.go({ at: 'session', session: TASK });
      await it.settle();
      it.stage().answer('session.start', () => {
        throw it.stage().refuse({ code: 'busy', message: 'box-1 takes no more.' });
      });
      await it.press('New terminal on box-1');
      expect(it.text()).toContain('box-1 takes no more.');
      expect(it.stage().nav.place()).toEqual({ at: 'session', session: TASK });
      expect(it.button('New terminal on box-1')?.getAttribute('disabled')).toBeNull();
    });

    test('folded to icons it is there with one press, and at the next visit too', async () => {
      await it.press('Fold the sidebar');
      expect(rows()).toEqual([]);
      expect(it.button('New task')).toBeDefined();
      const shortcuts = [...it.page().all('aside nav a[title]')];
      expect(shortcuts.map((a) => a.getAttribute('title'))).toEqual([
        'box-1',
        'box-2',
        expect.stringContaining('box-3-'),
        'box-4',
      ]);
      expect(shortcuts[0]?.getAttribute('aria-current')).toBe('location');
      expect(JSON.parse(it.kept.get('lol.side') ?? '').narrow).toBe(true);
      await it.press('Show the sidebar');
      expect(rows().length).toBeGreaterThan(8);
    });
  },
  { media: [ROOMY] },
);

describeStage('fleet', (it) => {
  const options = () => [...it.page().all('[role="option"]')].map((row) => row.textContent);

  test('with no server in view it asks which, and says what is on each', async () => {
    await it.settle();
    await it.press('Terminal');
    await it.until(() => options().length > 0);
    expect(it.stage().nav.sheet()).toEqual({ name: 'switch', pick: 'terminal' });
    expect(options()[0]).toStartWith('box-1acme/shop, acme/api');
    // Only those a terminal can open on.
    expect(options().join()).not.toContain('box-4');
    await it.type('dialog input', 'box-2');
    await it.key('dialog input', 'Enter');
    expect(it.asked('session.start')).toEqual([{ box: 'home/box-2', dir: '~', kind: 'shell' }]);
  });

  test('without a sidebar its page folds the servers, with the same arrows', async () => {
    it.stage().nav.go({ at: 'fleet' });
    await it.settle();
    const block = () =>
      [...it.page().all('main li')]
        .map((each) => each.textContent)
        .find((words) => words.startsWith('box-1'));
    const before = block();
    expect(before).toContain('acme/shop');
    const arrow = it.page().find('main button[aria-expanded]');
    if (arrow === null) expect.unreachable('no arrow');
    const list = `[id="${arrow.getAttribute('aria-controls')}"]`;
    it.page().fire(arrow, 'click');
    await it.settle();
    expect(it.page().find(list)?.hasAttribute('hidden')).toBe(true);
    expect(block()).toContain('1 runs');
    expect(block()).not.toContain('cpu');
  });
});
