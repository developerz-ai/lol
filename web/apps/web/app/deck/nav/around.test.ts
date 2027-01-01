// Getting around: the sidebar, the switcher, the keys, and what a tab says of itself.
import { spyOn } from 'bun:test';
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

type Press = Readonly<Record<string, unknown>>;

describeStage('fleet', (it) => {
  test('when the sidebar breaks, the page goes on and the settings stay in reach', async () => {
    it.stage().nav.go({ at: 'settings' });
    // The fleet names the servers too; only the settings have a menu for each.
    await it.until(() => it.button('More for box-1') !== undefined);
    const [id = ''] = it.stage().deck.sessionIds();
    const { goal } = it.stage().deck.session(id) ?? { goal: null };
    expect(it.page().find('aside')).not.toBeNull();
    // The store lets nothing like it in. Should it one day, this is what is left.
    const said = spyOn(globalThis, 'reportError').mockImplementation(() => undefined);
    it.stage().set(id, { goal: 5 as never });
    await it.settle();
    expect(String(said.mock.calls[0]?.[0])).toContain('TypeError');
    said.mockRestore();
    expect(it.page().find('aside')).toBeNull();
    const ways = [...it.page().all('nav a')].map((way) => way.getAttribute('href'));
    expect(ways).toContain('#/');
    expect(ways).toContain('#/settings');
    expect(it.button('More for box-1')).toBeDefined();
    expect(it.asked('distrust')).toHaveLength(1);
    it.stage().set(id, { goal });
    await it.settle();
  });
});

describeStage('switch', (it) => {
  const rows = () => [...it.page().all('[role="option"]')].map((row) => row.textContent);
  const picked = () =>
    [...it.page().all('[role="option"]')].findIndex(
      (row) => row.getAttribute('aria-selected') === 'true',
    );

  test('offers what waits for a person first, then the rest, servers and what can be done', async () => {
    await it.settle();
    expect(rows()[0]).toContain('acme/docs');
    expect(rows()[2]).toContain('acme/billing');
    expect(rows().join()).toContain('box-1203.0.113.10server');
    expect(rows().at(-1)).toContain('Settings');
    // Folders answer a search, they are not in the way of one.
    expect(rows().join()).not.toContain('dotfiles');
    expect(picked()).toBe(0);
  });

  test('says when nothing fits', async () => {
    await it.type('input', 'zebra');
    expect(rows()).toEqual([]);
    expect(it.page().el.textContent).toContain('Nothing fits “zebra”.');
    await it.key('input', 'ArrowDown');
    await it.key('input', 'Enter');
    expect(it.stage().nav.sheet()).toEqual({ name: 'switch' });
  });

  test('arrows walk the list round and round, other keys are typed', async () => {
    await it.type('input', '');
    expect(await it.key('input', 'ArrowDown')).toBe(true);
    expect(picked()).toBe(1);
    await it.key('input', 'ArrowUp');
    await it.key('input', 'ArrowUp');
    expect(picked()).toBe(rows().length - 1);
    expect(await it.key('input', 'a')).toBe(false);
    // The letters of a word that is still being put together.
    expect(await it.key('input', 'Enter', { isComposing: true })).toBe(false);
    const row = it.page().all('[role="option"]')[2];
    if (row === undefined) expect.unreachable('three rows');
    it.page().fire(row, 'pointermove');
    await it.settle();
    expect(picked()).toBe(2);
  });

  test('a folder begins a new task in it, a server opens', async () => {
    await it.type('input', 'dotfiles');
    expect(rows()).toHaveLength(1);
    expect(rows()[0]).toContain('new task in this folder');
    await it.type('input', 'box-4');
    await it.key('input', 'Enter');
    expect(it.stage().nav.place()).toEqual({ at: 'box', box: 'home/box-4' });
    expect(it.stage().nav.sheet()).toBeUndefined();
  });
});

describeStage('keys', (it) => {
  test('a sheet that "Back" takes away is closed first, or the focus would be lost', async () => {
    await it.settle();
    const dialog = it.page().find('dialog');
    expect(dialog?.getAttribute('open')).toBe('');
    it.stage().nav.close();
    await it.settle();
    expect(it.page().find('dialog')).toBeNull();
    expect(dialog?.getAttribute('open')).toBeNull();
    it.stage().nav.open({ name: 'keys' });
    await it.until(() => it.stage().nav.sheet()?.name === 'keys');
  });

  const press = async (key: string, more: Press = {}, on?: unknown): Promise<void> => {
    const event = Object.assign(new Event('keydown', { cancelable: true }), {
      key,
      code: '',
      altKey: false,
      ctrlKey: false,
      metaKey: false,
      ...more,
    });
    if (on !== undefined) Object.defineProperty(event, 'target', { value: on });
    dispatchEvent(event);
    await it.settle();
  };

  test('are listed as they are on this keyboard', async () => {
    await it.settle();
    const text = it.page().el.textContent;
    expect(text).toContain('Keys');
    expect(text).toContain('All servers');
    expect(text).toContain('The first nine tasks');
    await it.press('Close');
    expect(it.stage().nav.sheet()).toBeUndefined();
  });

  test('go to a task by its number, home, and open what they say', async () => {
    await press('2', { altKey: true, code: 'Digit2' });
    await it.until(() => it.stage().nav.place().at === 'session');
    const second = it.stage().deck.sessionIds()[1] ?? '';
    expect(it.stage().nav.place()).toEqual({ at: 'session', session: second });
    await press('9', { altKey: true, code: 'Digit9' });
    expect(it.stage().nav.place().at).toBe('session');
    await press('h');
    expect(it.stage().nav.place()).toEqual({ at: 'fleet' });
    await press('x');
    await press('?');
    expect(it.stage().nav.sheet()).toEqual({ name: 'keys' });
    const titles = () =>
      it
        .page()
        .all('dialog h3')
        .map((one) => one.textContent);
    await it.until(() => titles().length > 0);
    expect(titles()).toEqual(['Panes, also from inside a terminal', 'In the files window']);
    // Over a sheet letters do nothing, the switcher still opens.
    await press('h');
    await press('k', { ctrlKey: true });
    await it.until(() => it.stage().nav.sheet()?.name === 'switch');
    expect(it.stage().nav.sheet()).toEqual({ name: 'switch' });
    it.stage().nav.close();
    await it.settle();
    // In a menu a letter picks a row, and before a question it is nobody's.
    for (const holder of ['menu', 'dialog']) {
      const around = document.createElement(holder === 'dialog' ? 'dialog' : 'div');
      if (holder === 'menu') around.setAttribute('role', 'menu');
      const button = document.createElement('button');
      around.appendChild(button);
      await press('n', {}, button);
      expect(it.stage().nav.sheet()).toBeUndefined();
    }
    await press('n');
    await it.until(() => it.stage().nav.sheet()?.name === 'start');
    it.stage().nav.close();
    await it.settle();
  });

  test('the tab carries the name of the page and how many wait', async () => {
    expect(document.title).toBe('(3) Servers · lol');
    it.stage().nav.go({ at: 'box', box: 'home/box-2' });
    await it.settle();
    expect(document.title).toBe('(3) box-2 · lol');
    it.stage().nav.go({ at: 'settings' });
    await it.until(() => document.title === '(3) Settings · lol');
    for (const id of it.stage().deck.needs()) {
      it.stage().set(id, { state: 'done', unseen: false });
    }
    it.stage().nav.go({ at: 'fleet' });
    await it.settle();
    expect(document.title).toBe('Servers · lol');
    expect(it.text('main')).not.toContain('Waits for you');
  });

  test('a finished run counts as seen once its page is open in front of somebody', async () => {
    it.stage().set('home/3', { unseen: true });
    (document as { visibilityState: string }).visibilityState = 'hidden';
    it.stage().nav.go({ at: 'session', session: 'home/3' });
    await it.until(() => it.stage().nav.place().at === 'session');
    it.stage().tick(1000);
    await it.settle();
    expect(it.asked('session.seen')).toEqual([]);
    (document as { visibilityState: string }).visibilityState = 'visible';
    it.stage().tick(1000);
    await it.settle();
    expect(it.asked('session.seen')).toEqual([{ session: 'home/3' }]);
  });
});
