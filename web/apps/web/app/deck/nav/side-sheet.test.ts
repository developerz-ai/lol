// The way from one task to another on a phone, as a thumb uses it.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

describeStage('side-phone', (it) => {
  const HERE = 'home/1';
  const rows = () => [...it.page().all('dialog a[data-row]')];
  /** Answers whether the browser was kept from following the link itself. */
  const tap = async (href: string, held = {}) => {
    let stopped = false;
    const row = rows().findLast((each) => each.getAttribute('href') === href);
    if (row === undefined) expect.unreachable(`no row leads to ${href}`);
    // It rises to the frame, which follows every link; the micro-DOM leaves that to us.
    it.page().fire(it.page().find('main')?.parentNode as typeof row, 'click', {
      target: row,
      preventDefault: () => {
        stopped = true;
      },
      ...held,
    });
    await it.settle();
    return stopped;
  };

  test('it is the sidebar: what waits, then every server; the one in view is marked', async () => {
    const words = rows().map((row) => row.textContent.trim());
    expect(words[0]).toContain('Servers');
    expect(words[1]).toContain('acme/docs box-2');
    expect(words.join('\n')).toMatch(
      /box-1 203\.0\.113\.10\nThe cart.*57% acme\/shop\nterminal acme\/shop/,
    );
    const lit = rows().filter((row) => row.getAttribute('aria-current') === 'page');
    expect(lit.map((row) => row.getAttribute('href'))).toEqual(['#/session/home/1']);
    // A field would bring the keyboard up over the list.
    expect(it.page().find('dialog input')).toBeNull();
  });

  test('a row leads there, and back from there is where one was, without the sheet', async () => {
    expect(await tap('#/session/home/9')).toBe(true);
    // Once the page of the terminals is loaded.
    await it.until(() => it.stage().nav.sheet() === undefined);
    await it.arrives({ at: 'session', session: 'home/9' });
    it.stage().nav.back();
    await it.arrives({ at: 'session', session: HERE });
    expect(it.stage().nav.sheet()).toBeUndefined();
  });

  test('the head of a page opens it, and says how much waits elsewhere', async () => {
    const count = () => it.page().find('main header button span[title]');
    await it.until(() => count()?.textContent.trim() === '3');
    it.stage().nav.go({ at: 'session', session: 'home/2' }, { replace: true });
    await it.settle();
    // The one in view says itself that it waits.
    expect(count()?.textContent.trim()).toBe('2');
    it.stage().nav.go({ at: 'session', session: HERE }, { replace: true });
    await it.settle();
    // It is called by what stands on it, and then by what it does.
    const head = it.page().find('main header h1')?.textContent ?? 'none';
    const button = it.button('Switch to a task, server or folder');
    expect(button?.getAttribute('aria-label') ?? null).toBeNull();
    expect(button?.textContent.startsWith(head)).toBe(true);
    await it.press('Switch to a task, server or folder');
    expect(it.stage().nav.sheet()).toEqual({ name: 'side' });
    await it.until(() => rows().length > 0);
  });

  test('the row one is on closes it, and what is held with Ctrl is the browser’s', async () => {
    for (const key of ['ctrlKey', 'metaKey', 'shiftKey']) {
      expect(await tap('#/session/home/9', { [key]: true })).toBe(false);
    }
    expect(it.stage().nav.sheet()).toEqual({ name: 'side' });
    await tap('#/session/home/1');
    expect(it.stage().nav.sheet()).toBeUndefined();
    expect(it.stage().nav.place()).toEqual({ at: 'session', session: HERE });
  });

  test('a link of the page goes the same way, and one to another site does not', async () => {
    const frame = it.page().find('main')?.parentNode as ReturnType<typeof rows>[number];
    const press = (target: unknown): void => {
      it.page().fire(frame, 'click', { target, preventDefault: () => undefined });
    };
    const anchor = (href: string) => {
      const link = document.createElement('a');
      link.setAttribute('href', href);
      return link;
    };
    for (const other of [anchor('https://example.com/#/box/home/box-1'), frame]) press(other);
    await it.settle();
    expect(it.stage().nav.place()).toEqual({ at: 'session', session: HERE });
    press(anchor('#/box/home/box-1'));
    await it.arrives({ at: 'box', box: 'home/box-1' });
    it.stage().nav.back();
    await it.arrives({ at: 'session', session: HERE });
  });

  test('a window that is narrow shows the keys from here, as there is no sidebar', async () => {
    it.stage().nav.open({ name: 'side' });
    await it.until(() => rows().length > 0);
    await it.press('Keys');
    await it.until(() => it.stage().nav.sheet()?.name === 'keys');
  });

  test('its field leads to the search, and a server starts work from here', async () => {
    it.stage().nav.open({ name: 'side' });
    await it.until(() => rows().length > 0);
    await it.press('Task, server or folder');
    await it.until(() => it.stage().nav.sheet()?.name === 'switch');
    expect(it.stage().nav.sheet()).toEqual({ name: 'switch' });
    it.stage().nav.open({ name: 'side' });
    await it.until(() => rows().length > 0);
    await it.press('New task on box-2');
    await it.until(() => it.stage().nav.sheet()?.name === 'start');
    expect(it.stage().nav.sheet()).toMatchObject({ name: 'start', box: 'home/box-2' });
  });
});
