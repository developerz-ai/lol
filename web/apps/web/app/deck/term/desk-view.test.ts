// Tabs, panes and what `exit` does, as a browser runs them, over xterm without a screen.
import { expect, test } from '@ultimat3/testing';
import { browser } from '../../../test/browser';
import { type Driver, describeStage } from '../../../test/stage';
import { ROOMY } from '../parts/media';

const TASK = 'home/1';
const SHELL = 'home/6';
const HTOP = 'home/9';
/** Between two panes; the sidebar has one of its own. */
const LINE = 'main [role="separator"]';

const about = (it: Driver) => {
  const tabs = () => [...it.page().all('[role="tab"]')].map((tab) => tab.textContent);
  /** The panes that are seen, and which of them has the keys. */
  const panes = () =>
    [...it.page().all('[data-pane]')]
      .filter((pane) => !pane.hasAttribute('hidden'))
      .map((pane) => pane.getAttribute('data-pane'));
  return {
    tabs,
    panes,
    choose: async (words: string) => {
      const tab = [...it.page().all('[role="tab"]')].find((each) => each.textContent === words);
      if (tab === undefined) expect.unreachable(`no tab ${words}: ${tabs().join()}`);
      it.page().fire(tab, 'click');
      await it.settle();
    },
    /** Gives every terminal that waits for it a room, as a browser does at the first drawing. */
    layOut: async () => {
      for (const place of it.page().all('[data-state] > div')) {
        it.page().resize(place, { width: 600, height: 300 });
      }
      await it.settle();
    },
  };
};

const task = browser();
describeStage(
  'terminal',
  (it) => {
    const { tabs, panes, choose, layOut } = about(it);

    test('a split that is refused says why and leaves the page as it was', async () => {
      await it.until(() => task.fake.terminals.length === 1);
      it.stage().answer('session.start', () => {
        throw it.stage().refuse({ code: 'offline', message: 'box-1 does not answer.' });
      });
      // Files says its name, the rest are signs with theirs in the tooltip.
      const tools = [...it.page().all('main button[aria-label]')].map((each) =>
        each.getAttribute('aria-label'),
      );
      expect(it.button('Files')?.textContent).toBe('Files');
      expect(tools.slice(tools.indexOf('New terminal (Alt Shift T)'))).toEqual([
        'New terminal (Alt Shift T)',
        'Split to the right (Alt Shift R)',
        'Split down (Alt Shift D)',
        'Close the terminal (Alt Shift X)',
      ]);
      // lol's own terminal goes with its task: the cross has its place and does nothing.
      expect(it.button('Close the terminal (Alt Shift X)')?.hasAttribute('disabled')).toBe(true);
      await it.press('Split to the right');
      expect(it.text()).toContain('box-1 does not answer.');
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell']);
      expect(panes()).toEqual(['term']);
      const { dir } = it.stage().deck.session(TASK) ?? {};
      expect(it.asked('session.start')).toEqual([
        { box: 'home/box-1', dir, kind: 'shell', beside: TASK },
      ]);
    });

    test('going from tab to tab makes no terminal anew', async () => {
      await choose('Shell');
      expect(it.stage().nav.place()).toMatchObject({ tab: SHELL });
      await it.until(() => task.fake.terminals.length === 2);
      await choose('Agent');
      expect(it.stage().nav.place()).toEqual({ at: 'session', session: TASK });
      await choose('Shell');
      expect(task.fake.terminals.map(({ disposed }) => disposed)).toEqual([false, false]);
    });

    test('a key splits from inside a terminal, in the folder that one is in now', async () => {
      it.stage().answer('session.start', it.stage().usual('session.start'));
      expect(task.hold('R').defaultPrevented).toBe(true);
      await it.until(() => panes().length === 2 && !panes().includes('new:2'));
      const [left, fresh] = panes();
      expect(left).toBe(SHELL);
      expect(it.stage().nav.place()).toMatchObject({ session: TASK, tab: fresh ?? '' });
      expect(it.asked('session.start').at(-1)).toMatchObject({ like: SHELL, beside: TASK });
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell | Shell 2']);
      // The one that was there is the same.
      await it.until(() => task.fake.terminals.length === 3);
      expect(task.fake.terminals[1]?.disposed).toBe(false);
      expect(it.kept.get('lol.desks')).toContain(fresh ?? 'nothing');
      // The sidebar has the two as one group, and nothing else in it.
      const grouped = [...it.page().all('aside nav a[data-row]')].filter((row) =>
        row.getAttribute('title')?.endsWith('side by side with others'),
      );
      expect(grouped.map((row) => row.getAttribute('href'))).toEqual([
        expect.stringContaining(encodeURIComponent(SHELL.split('/')[1] ?? '')),
        expect.stringContaining(encodeURIComponent(fresh?.split('/')[1] ?? '')),
      ]);
      expect(it.page().find(LINE)?.getAttribute('aria-valuenow')).toBe('50');
    });

    test('keys and the line itself move the focus and the size', async () => {
      const share = () => it.page().find(LINE)?.getAttribute('aria-valuenow');
      task.hold('ArrowLeft');
      await it.settle();
      expect(it.stage().nav.place()).toMatchObject({ tab: SHELL });
      task.hold('+');
      await it.settle();
      expect(share()).toBe('55');
      await it.key(LINE, 'ArrowRight');
      expect(share()).toBe('57');
      expect(await it.key(LINE, 'ArrowUp')).toBe(false);
      it.page().fire(LINE, 'dblclick');
      await it.settle();
      expect(share()).toBe('50');
    });

    test('beyond the last pane the arrow leaves the terminals, and any of them leads back', async () => {
      await layOut();
      const on = (name: string) =>
        (document.activeElement as Element | null)?.getAttribute(name) ?? null;
      const keys = () => task.fake.terminals[1]?.focused ?? 0;
      // A terminal keeps Tab: without this a keyboard is caught in it.
      expect(task.hold('ArrowUp').defaultPrevented).toBe(true);
      expect([on('role'), on('aria-selected')]).toEqual(['tab', 'true']);
      const before = keys();
      task.hold('ArrowRight');
      await it.settle();
      expect([keys(), it.stage().nav.place()]).toEqual([
        before + 1,
        expect.objectContaining({ tab: SHELL }),
      ]);
      // What xterm itself would have: here it only counts.
      const inIt = () =>
        (it.page().find(`[data-pane="${SHELL}"]`) as unknown as HTMLElement | null)?.focus();
      inIt();
      // The small document of a test finds nothing.
      const { querySelector } = document;
      document.querySelector = ((each: string) => it.page().find(each)) as never;
      task.hold('ArrowLeft');
      document.querySelector = querySelector;
      expect([on('aria-current'), on('href')]).toEqual([
        'page',
        expect.stringContaining(encodeURIComponent(SHELL.split('/')[1] ?? '')),
      ]);
      task.hold('ArrowLeft');
      expect(keys()).toBe(before + 2);
      inIt();
      // There is nothing below, and the text that is written to lol has these keys of its own.
      expect(task.hold('ArrowDown').defaultPrevented).toBe(false);
      await choose('Agent');
      expect(task.hold('ArrowLeft').defaultPrevented).toBe(false);
      await choose('Shell | Shell 2');
      task.hold('ArrowLeft');
      await it.settle();
    });

    test('exit closes the pane at once, whatever the last command said', async () => {
      await layOut();
      const fresh = panes()[1] ?? '';
      task.hold('ArrowRight');
      await it.until(() => it.stage().term(fresh) !== undefined);
      task.fake.terminals[2]?.input('\r');
      it.stage().term(fresh)?.end(undefined, 127);
      await it.settle();
      expect(panes()).toEqual([SHELL]);
      expect(it.stage().nav.place()).toMatchObject({ tab: SHELL });
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell']);
      expect(it.asked('session.close').at(-1)).toEqual({ session: fresh });
    });

    test('a shell that broke stays with its reason, and Enter starts one in its place', async () => {
      await it.until(() => it.stage().term(SHELL) !== undefined);
      it.stage().term(SHELL)?.end(undefined, 137);
      it.stage().drop(SHELL);
      await it.settle();
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell']);
      expect(it.text('[role="alert"]')).toContain('killed (code 137)');
      task.fake.terminals[1]?.input('\r');
      await it.until(() => it.page().find('[role="alert"]') === null);
      expect(it.asked('session.start').at(-1)).toMatchObject({ like: SHELL });
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell']);
      expect(it.stage().nav.place()).not.toMatchObject({ tab: SHELL });
    });

    test('a line that is moved takes no key from it, and tells the server no size', async () => {
      const count = task.fake.terminals.length;
      task.hold('R');
      await it.until(() => panes().length === 2 && !panes().some((id) => id?.startsWith('new:')));
      await it.until(() => task.fake.terminals.length > count);
      await layOut();
      await it.until(() => it.stage().term(panes()[1] ?? '') !== undefined);
      const seen = () => [it.stage().sizes.length, task.fake.terminals.map((one) => one.focused)];
      const before = seen();
      for (let round = 0; round < 4; round += 1) await it.key(LINE, 'ArrowLeft');
      expect(it.page().find(LINE)?.getAttribute('aria-valuenow')).toBe('42');
      expect(seen()).toEqual(before);
      // Nor does a server that says how it is.
      it.stage().setBox('home/box-1', { name: 'box-1' });
      await it.settle();
      expect(seen()).toEqual(before);
    });

    test('closed through the question, the next one has the keys', async () => {
      const [left = '', right = ''] = panes().map((id) => id ?? '');
      it.stage().set(right, { runs: 'htop' });
      await it.settle();
      const next = task.fake.terminals.at(-2);
      if (next === undefined) expect.unreachable('two terminals');
      // As in a browser: what lies under an open dialog takes no focus.
      let given = 0;
      const focus = next.focus.bind(next);
      next.focus = () => {
        focus();
        if (it.page().find('dialog') === null) given += 1;
      };
      await it.press('Close htop');
      await it.press('Close the terminal');
      await it.until(() => it.page().find('dialog') === null);
      expect(panes()).toEqual([left]);
      expect(given).toBeGreaterThan(0);
    });

    test('after Enter it asks until the server was looked at again: a program may run by now', async () => {
      const [id = ''] = panes().map((pane) => pane ?? '');
      const look = async (at: number): Promise<void> => {
        const { vitals } = it.stage().deck.box('home/box-1') ?? {};
        if (vitals === undefined) expect.unreachable('box-1 has numbers');
        it.stage().setBox('home/box-1', { vitals: { ...vitals, at } });
        await it.settle();
      };
      expect(it.stage().watched()).toContain('home/box-1');
      task.fake.terminals.at(-2)?.input('bun run build\r');
      const closed = it.asked('session.close').length;
      // The first look may have begun before the key.
      for (const at of [1, 2]) {
        task.hold('X');
        await it.until(() => it.page().find('dialog') !== null);
        expect(it.text('dialog')).toContain('What runs in it ends.');
        await it.press('Keep it');
        await it.until(() => it.page().find('dialog') === null);
        await look(at);
      }
      expect(it.asked('session.close')).toHaveLength(closed);
      expect(panes()).toEqual([id]);
    });

    test('each tab has its cross, the agent and lol’s own terminal have none', async () => {
      const crosses = () =>
        it
          .page()
          .all('[role="tab"]')
          .flatMap((tab) => [...(tab.parentNode as unknown as Element).querySelectorAll('button')])
          .map((button) => button.getAttribute('aria-label'))
          .filter((label) => label !== null);
      expect(crosses()).toEqual(['Close Shell']);
      // The list is of tabs alone: a cross in it would be counted and read out as one.
      const list = it.page().find('[role="tablist"]');
      const ids = it
        .page()
        .all('[role="tab"]')
        .map((tab) => tab.getAttribute('id'));
      expect(ids.length).toBe(tabs().length);
      expect(list?.getAttribute('aria-owns')?.split(' ')).toEqual(ids as string[]);
      expect(list?.querySelector('button') ?? null).toBeNull();
      const asked = it.asked('session.start').length;
      it.stage().answer('session.start', it.stage().usual('session.start'));
      task.hold('T');
      await it.until(() => it.asked('session.start').length > asked && tabs().length === 4);
      const place = it.stage().nav.place();
      const made = place.at === 'session' ? (place.tab ?? '') : '';
      it.stage().set(made, { runs: null });
      await it.settle();
      // The middle button, or Delete on the tab, does the same.
      await it.key('[role="tab"][aria-selected="true"]', 'Delete');
      expect(it.asked('session.close').at(-1)).toEqual({ session: made });
      expect(tabs()).toHaveLength(3);
    });

    test('one at its prompt closes at a press; where something runs it asks', async () => {
      const place = it.stage().nav.place();
      const id = place.at === 'session' ? (place.tab ?? '') : '';
      it.stage().set(id, { runs: 'htop' });
      await it.settle();
      expect(tabs()).toEqual(['Agent', 'Terminal', 'htop']);
      const closed = it.asked('session.close').length;
      await it.press('Close htop');
      expect(it.text('dialog')).toContain('What runs in it ends.');
      expect(it.asked('session.close')).toHaveLength(closed);
      await it.press('Keep it');
      it.stage().set(id, { runs: null });
      await it.settle();
      task.hold('X');
      await it.settle();
      expect(it.asked('session.close').at(-1)).toEqual({ session: id });
      expect(tabs()).toEqual(['Agent', 'Terminal']);
      // Back to what was in front before it.
      expect(panes()).toEqual(['agent']);
    });
  },
  { globals: task.globals, media: [ROOMY] },
);

const server = browser();
describeStage(
  'shells',
  (it) => {
    const { tabs, panes, layOut } = about(it);

    test('the terminals of a server have one page: another one is a tab of it', async () => {
      await it.until(() => server.fake.terminals.length === 1);
      expect(it.text('main h1')).toBe('box-2');
      expect(it.text('main header')).toContain('htop · ~');
      expect(tabs()).toEqual(['htop']);
      await it.press('New terminal (Alt Shift T)');
      await it.until(() => server.fake.terminals.length === 2);
      expect(server.fake.terminals[0]?.disposed).toBe(false);
      expect(it.asked('session.start')).toEqual([
        { box: 'home/box-2', dir: '/home/me', kind: 'shell', like: HTOP },
      ]);
      expect(tabs()).toHaveLength(2);
    });

    test('from a server to another and back: the same terminal, nothing asked of the server', async () => {
      await layOut();
      await it.until(() => it.stage().term(HTOP) !== undefined);
      const here = it.stage().nav.place();
      const [first] = server.fake.terminals;
      const opened = () => it.stage().sizes.filter(({ session }) => session === HTOP).length;
      const go = (session: string, tab?: string): void =>
        it.stage().nav.go({ at: 'session', session, ...(tab ? { tab } : {}) }, { replace: true });
      go(HTOP);
      await it.settle();
      const cards = server.fake.cards;
      go(TASK, SHELL);
      await it.until(() => panes().includes(SHELL));
      await it.until(() => server.fake.terminals.length === 3);
      expect(first?.disposed).toBe(false);
      expect(server.fake.cards).toBeLessThanOrEqual(cards);
      // It goes on over there, and what it says meanwhile is on it.
      it.stage()
        .term(HTOP)
        ?.data(new TextEncoder().encode('meanwhile'), () => {});
      expect(first?.written).toContain('meanwhile');
      const before = opened();
      go(HTOP);
      await it.until(() => panes().includes(HTOP));
      await it.settle();
      expect(server.fake.terminals).toHaveLength(3);
      expect(it.page().find('[data-state]')?.getAttribute('data-state')).toBe('live');
      // Its size again, as another page may have had it; no terminal anew.
      expect(opened()).toBeLessThanOrEqual(before + 1);
      expect(it.stage().term(HTOP)).toBeDefined();
      it.stage().nav.go(here, { replace: true });
      await it.settle();
    });

    test('a tmux of somebody else can be closed as well, and always asks', async () => {
      const place = it.stage().nav.place();
      it.stage().set(HTOP, { external: true, runs: null });
      it.stage().nav.go({ at: 'session', session: HTOP }, { replace: true });
      await it.settle();
      expect(panes()).toEqual([HTOP]);
      expect(it.text('main')).not.toContain('Agent');
      server.hold('X');
      await it.until(() => it.page().find('dialog') !== null);
      expect(it.text('dialog')).toContain('It was not started from here');
      await it.press('Keep it');
      expect(it.asked('session.close')).toEqual([]);
      // Left with a key of its own (Ctrl-B D) it goes on without us: nothing is closed by that.
      await layOut();
      await it.until(() => it.stage().term(HTOP) !== undefined);
      it.stage().term(HTOP)?.end(undefined, undefined);
      await it.settle();
      expect(it.asked('session.close')).toEqual([]);
      expect(panes()).toEqual([HTOP]);
      await it.press('Open again');
      expect(it.button('Open again')).toBeUndefined();
      // Said yes to, it is the one that was there at the question, whoever has its name by then.
      const { startedAt } = it.stage().deck.session(HTOP) ?? {};
      const before = tabs();
      server.hold('X');
      await it.until(() => it.page().find('dialog') !== null);
      it.stage().set(HTOP, { startedAt: (startedAt ?? 0) + 60_000 });
      it.stage().answer('session.close', () => {
        throw it.stage().refuse({ code: 'not_ours', message: 'It was left alone.' });
      });
      await it.press('Close the terminal');
      expect(it.asked('session.close')).toEqual([{ session: HTOP, startedAt }]);
      expect(it.text()).toContain('It was left alone.');
      expect(tabs()).toEqual(before);
      it.stage().answer('session.close', it.stage().usual('session.close'));
      it.stage().set(HTOP, { external: false, runs: 'htop' });
      await it.settle();
      it.stage().nav.go(place, { replace: true });
    });

    test('after the last one is where one came from', async () => {
      await layOut();
      for (const shell of [panes()[0] ?? '', HTOP]) {
        await it.until(() => it.stage().term(shell) !== undefined);
        it.stage().term(shell)?.end(undefined, 0);
        await it.settle();
        await layOut();
      }
      expect(it.stage().nav.place()).toEqual({ at: 'fleet' });
    });
  },
  { globals: server.globals, media: [ROOMY] },
);

const phone = browser();
describeStage(
  'terminal-phone',
  (it) => {
    const { tabs, panes, choose } = about(it);

    test('on a phone every pane is a tab, and nothing is split', async () => {
      await it.until(() => tabs().length === 3);
      expect(tabs()).toEqual(['Agent', 'Terminal', 'Shell']);
      expect(panes()).toEqual(['term']);
      expect(it.button('Split to the right')).toBeUndefined();
      phone.hold('R');
      await it.settle();
      expect(it.asked('session.start')).toEqual([]);
      const moved: (string | null)[] = [];
      for (const [at, tab] of it.page().all('[role="tab"]').entries()) {
        const cell = tab.parentNode ?? tab;
        // With its cross, each 100 wide, and the list shows 250 of them.
        Object.assign(cell, {
          getBoundingClientRect: () => ({ left: at * 100, right: at * 100 + 100 }),
          scrollIntoView: () => moved.push(tab.textContent),
        });
      }
      const list = it.page().find('[role="tab"]')?.parentNode?.parentNode as unknown as HTMLElement;
      Object.assign(list, {
        scrollLeft: 0,
        getBoundingClientRect: () => ({ left: 0, right: 250 }),
      });
      await choose('Shell');
      expect(panes()).toEqual([SHELL]);
      expect(it.page().find(LINE)).toBeNull();
      // Of many tabs the one in front may lie beyond the edge. In a low window the page scrolls them
      // away, and must not be taken back from what somebody reads there: the list alone is moved.
      expect([list.scrollLeft, moved]).toEqual([50, []]);
      expect(it.button('Close Shell')).toBeDefined();
      await it.press('Keys');
      // It is there once its part of the script is.
      await it.until(() => it.stage().nav.sheet() !== undefined);
      expect(it.stage().nav.sheet()).toEqual({ name: 'keys' });
      // In a terminal the keys for its panes come first.
      const titles = () =>
        it
          .page()
          .all('dialog h3')
          .map((one) => one.textContent);
      await it.until(() => titles().length > 0);
      expect(titles()).toEqual([
        ...['Panes, also from inside a terminal', 'Everywhere', 'In the files window'],
      ]);
      expect(it.asked('session.close')).toEqual([]);
    });
  },
  {
    globals: phone.globals,
    media: ['(pointer: coarse)'],
    kept: {
      'lol.desks': JSON.stringify([
        [TASK, [{ way: 'row', at: 0.5, first: 'term', second: SHELL }]],
      ]),
    },
  },
);
