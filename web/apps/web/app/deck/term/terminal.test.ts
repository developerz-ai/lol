// The terminal and its tabs as a browser runs them, over xterm without a screen.
import { describe, expect, test } from '@ultimat3/testing';
import { fakeXterm } from '../../../test/fake-xterm';
import { describeStage } from '../../../test/stage';

const PLACE = '[data-state] > div';

const browser = () => {
  const fake = fakeXterm();
  const clip = { text: '', refuses: false };
  const allowed = async <T>(value: () => T): Promise<T> => {
    if (clip.refuses) throw new TypeError('The page may not.');
    return value();
  };
  const load = { fails: false, asked: 0 };
  const win = new EventTarget();
  const globals = {
    lolXterm: async () => {
      load.asked += 1;
      if (load.fails) throw new TypeError('The file did not come.');
      return fake.module;
    },
    getComputedStyle: () => ({ getPropertyValue: () => '10 20 30' }),
    MutationObserver: class {
      observe(): void {}
      disconnect(): void {}
    },
    CSSStyleSheet: class {
      replaceSync(): void {}
    },
    visualViewport: Object.assign(new EventTarget(), { scale: 1, offsetTop: 0, height: 800 }),
    addEventListener: win.addEventListener.bind(win),
    removeEventListener: win.removeEventListener.bind(win),
    navigator: {
      userAgent: '',
      platform: 'Linux',
      clipboard: {
        writeText: (text: string) =>
          allowed(() => {
            clip.text = text;
          }),
        readText: () => allowed(() => clip.text),
      },
    },
  };
  return { fake, clip, load, win, globals };
};

const desk = browser();
desk.load.fails = true;
describeStage(
  'terminal',
  (it) => {
    const state = (index = 0) => it.page().all('[data-state]')[index]?.getAttribute('data-state');
    const place = () => it.page().find(PLACE);
    const said = (id = 'home/1') => it.stage().term(id);
    const bytes = (text: string) => new TextEncoder().encode(text);

    test('when xterm does not come it says so, and comes when asked again', async () => {
      await it.until(() => state() === 'ended');
      expect(it.stage().sizes).toEqual([]);
      desk.load.fails = false;
      await it.press('Open again');
      await it.until(() => desk.fake.terminals.length === 1);
    });

    test('it opens once it has room, in the size of that room', async () => {
      expect(it.stage().sizes).toEqual([]);
      const el = place();
      if (el === null) expect.unreachable('no place for the screen');
      it.page().resize(el, { width: 600, height: 300 });
      await it.until(() => it.stage().sizes.length > 0);
      expect(it.stage().sizes[0]).toEqual({ session: 'home/1', cols: 100, rows: 30 });
      expect(state()).toBe('live');
      said()?.data(bytes('$ '), () => {});
      expect(desk.fake.terminals[0]?.written).toContain('$ ');
      desk.fake.terminals[0]?.input('ls\r');
      expect(it.stage().typed).toEqual(['ls\r']);
      // Where a mouse points one types at once.
      expect(desk.fake.terminals[0]?.focused).toBeGreaterThan(0);
    });

    test('what is selected is copied, and a browser that forbids it is named', async () => {
      desk.fake.terminals[0]?.osc.get(52)?.(`c;${btoa('sha')}`);
      await it.settle();
      expect(desk.clip.text).toBe('sha');
      expect(it.text('main')).toContain('Copied');
      desk.clip.refuses = true;
      desk.fake.terminals[0]?.osc.get(52)?.(`c;${btoa('other')}`);
      await it.settle();
      expect(desk.clip.text).toBe('sha');
      expect(it.text('main')).not.toContain('Copied');
      desk.clip.refuses = false;
    });

    test('a link asks before it opens: the whole address, to open or to copy', async () => {
      const href = 'https://example.com/a/long/way?token=1#end';
      desk.fake.follow(href);
      await it.until(() => it.page().find('dialog') !== null);
      expect(it.stage().nav.sheet()).toEqual({ name: 'link', href });
      expect(it.text('dialog')).toContain('Open example.com?');
      expect(it.text('dialog p')).toBe(href);
      const link = it.page().find('dialog footer a');
      expect(link?.getAttribute('href')).toBe(href);
      expect(link?.getAttribute('target')).toBe('_blank');
      expect(document.activeElement as unknown).toBe(link);
      desk.clip.refuses = true;
      await it.press('Copy');
      expect(it.stage().nav.sheet()).toBeDefined(); // to be copied by hand
      desk.clip.refuses = false;
      await it.press('Copy');
      expect(desk.clip.text).toBe(href);
      expect(it.stage().nav.sheet()).toBeUndefined();
      desk.fake.follow(href);
      await it.until(() => it.page().find('dialog') !== null);
      await it.press('Open in a new tab');
      expect(it.stage().nav.sheet()).toBeUndefined();
      // A program can call anything a link: only a web page is asked about.
      for (const link of ['javascript:alert(1)', 'file:///etc/passwd', 'data:text/html,x', '']) {
        desk.fake.follow(link);
        desk.fake.terminals[0]?.activate(link);
        await it.settle();
        expect(it.stage().nav.sheet()).toBeUndefined();
      }
      desk.fake.terminals[0]?.activate(href);
      await it.until(() => it.stage().nav.sheet() !== undefined);
      await it.press('Cancel');
      expect(it.stage().nav.sheet()).toBeUndefined();
    });

    test('a server that goes away is waited for; the screen stays until the new one is here', async () => {
      it.stage().setRelay('home', { state: 'lost' });
      await it.settle();
      expect(state()).toBe('lost');
      expect(desk.fake.terminals[0]?.written).not.toContain('\x1bc');
      it.stage().setRelay('home', { state: 'online' });
      // The store opens it again by itself.
      said()?.open();
      said()?.data(bytes('again'), () => {});
      expect(desk.fake.terminals[0]?.written).toEndWith('\x1bcagain');
      await it.settle();
      expect(state()).toBe('live');
    });

    test('a shell that ended says why, and opens again', async () => {
      said()?.end({ code: 'not_running', message: 'lol is not running.', fix: 'Resume it.' });
      await it.settle();
      expect(it.text('[role="alert"]')).toContain('lol is not running.');
      expect(it.text('[role="alert"]')).toContain('Resume it.');
      await it.press('Open again');
      expect(state()).toBe('live');
      said()?.end(undefined);
      await it.settle();
      expect(it.text('[role="alert"]')).not.toContain('lol is not running.');
      await it.press('Open again');
    });

    test('coming back to the page makes it as large as it is here', async () => {
      const before = it.stage().sizes.length;
      desk.win.dispatchEvent(new Event('focus'));
      expect(it.stage().sizes.length).toBe(before + 1);
    });

    test('Enter opens lol’s own terminal again; Enter while it is lost tries now', async () => {
      const opened = () => it.stage().sizes.length;
      const before = opened();
      said()?.end({ code: 'busy', message: 'The server takes no more.' });
      await it.settle();
      desk.fake.terminals[0]?.input('x');
      expect(opened()).toBe(before);
      desk.fake.terminals[0]?.input('\r');
      expect(opened()).toBe(before + 1);
      it.stage().setRelay('home', { state: 'lost' });
      await it.settle();
      desk.fake.terminals[0]?.input('\r');
      await it.settle();
      // Not at the end of a pause that grew while a laptop slept.
      expect(it.stage().deck.relayOf('home')?.state()).toBe('connecting');
      it.stage().setRelay('home', { state: 'online' });
      it.stage().setBox('home/box-1', { state: 'offline' });
      await it.settle();
      expect(state()).toBe('lost');
      desk.fake.terminals[0]?.input('\r');
      expect(it.asked('box.reconnect')).toEqual([{ box: 'home/box-1' }]);
      it.stage().setBox('home/box-1', { state: 'online' });
      await it.settle();
    });

    test('lol’s own terminal goes with its page: else the relay thinks that somebody looks', async () => {
      expect(desk.fake.terminals[0]?.disposed).toBe(false);
      expect(said()).toBeDefined();
      it.stage().nav.go({ at: 'fleet' });
      await it.until(() => desk.fake.terminals[0]?.disposed === true);
      expect(said()).toBeUndefined();
    });
  },
  { globals: desk.globals },
);

const phone = browser();
describeStage(
  'terminal-phone',
  (it) => {
    const terminal = () => phone.fake.terminals[0];
    const typed = () => it.stage().typed.join('');

    test('a finger’s terminal waits for a tap before the keyboard comes', async () => {
      await it.until(() => phone.fake.terminals.length === 1);
      const el = it.page().find(PLACE);
      if (el === null) expect.unreachable('no place for the screen');
      it.page().resize(el, { width: 390, height: 500 });
      await it.until(() => it.stage().sizes.length > 0);
      expect(terminal()?.focused).toBe(0);
    });

    test('the bar has the keys the keyboard has not', async () => {
      for (const key of ['Esc', 'Tab', '|', '~']) await it.press(key);
      expect(typed()).toBe('\x1b\t|~');
      // Who says what to press says what stands there: the name of each holds its words.
      const keys = it.page().all('[role="toolbar"] button');
      const written = keys.filter((key) => key.textContent.trim() !== '');
      expect(written.length).toBeGreaterThan(6);
      for (const key of written) {
        expect(`${key.getAttribute('aria-label')} `).toContain(`${key.textContent.trim()} `);
      }
    });

    test('Ctrl holds for one key, tapped twice it stays, a third tap lets go', async () => {
      const ctrl = () => it.button('Ctrl')?.getAttribute('aria-pressed');
      const from = typed().length;
      await it.press('Ctrl');
      expect(ctrl()).toBe('true');
      terminal()?.input('c');
      await it.settle();
      expect(ctrl()).toBe('false');
      await it.press('Ctrl');
      await it.press('Ctrl');
      terminal()?.input('a');
      terminal()?.input('d');
      await it.settle();
      expect(ctrl()).toBe('true');
      await it.press('Ctrl');
      terminal()?.input('e');
      expect(typed().slice(from)).toBe('\x03\x01\x04e');
    });

    describe('a path under a tap', () => {
      const found = { path: '/w/shop/src/a.ts', kind: 'file', root: '/w/shop' } as const;
      const session = () => it.stage().deck.session('home/1');
      /** As much of xterm as the paths are read from: one row, a cell for each letter. */
      const write = (words: string): void => {
        const screen = terminal();
        if (screen === undefined) expect.unreachable('no terminal');
        let letter = '';
        const cell = { getChars: () => letter, getWidth: () => 1 };
        const getCell = (x: number) => {
          letter = words[x] ?? '';
          return cell;
        };
        const { active } = screen.buffer;
        const { getLine } = active;
        const row = (at: number) => ({ ...getLine(at), isWrapped: false, getCell });
        Object.assign(active, { getNullCell: () => cell, getLine: row });
        it.stage().answer('files.changed', () => ({ files: [], more: false }));
        it.stage().answer('files.list', ({ dir }) => ({ dir, entries: [], more: false }));
        it.stage().answer('files.read', () => ({ text: 'a', stamp: '1' }));
      };
      const tap = async (): Promise<void> => {
        const before = it.asked('files.find').length;
        const at = { clientX: 3, clientY: 3, button: 0 };
        it.page().fire(PLACE, 'mousedown', at);
        it.page().fire(PLACE, 'mouseup', at);
        await it.until(() => it.asked('files.find').length > before);
      };

      const close = async (): Promise<void> => {
        it.stage().nav.close();
        await it.until(() => it.stage().nav.sheet() === undefined && !it.page().find('dialog'));
      };

      test('opens the files of its server, at its line', async () => {
        write('src/a.ts:12: an error');
        it.stage().answer('files.find', ({ paths }) => paths.map(() => found));
        await tap();
        await it.until(() => it.stage().nav.sheet() !== undefined);
        const { box = '', dir = '' } = session() ?? {};
        expect(it.asked('files.find')).toEqual([{ box, dirs: [dir], paths: ['src/a.ts'] }]);
        expect(it.stage().nav.sheet()).toEqual({
          ...{ name: 'files', box, of: 'home/1', dir, at: { ...found, line: 12 } },
        });
        await close();
      });

      test('that is answered late takes no place from what was opened meanwhile', async () => {
        write('src/late.ts');
        const { promise, resolve } = Promise.withResolvers<void>();
        it.stage().answer('files.find', async ({ paths }) => {
          await promise;
          return paths.map(() => found);
        });
        await tap();
        it.stage().nav.open({ name: 'keys' });
        await it.until(() => it.stage().nav.sheet()?.name === 'keys');
        resolve();
        await it.settle();
        await it.until(() => it.stage().nav.sheet() !== undefined);
        expect(it.stage().nav.sheet()).toEqual({ name: 'keys' });
        await close();
      });

      test('opens also where nobody knows the folder, when it is absolute', async () => {
        write('/w/shop/src/a.ts');
        it.stage().answer('files.find', ({ paths }) => paths.map(() => found));
        const was = session();
        if (was === undefined) expect.unreachable('no session');
        it.stage().drop(was.id);
        it.stage().add({ ...was, dir: '' });
        await it.settle();
        await tap();
        await it.until(() => it.stage().nav.sheet() !== undefined);
        expect(it.asked('files.find').at(-1)).toMatchObject({ dirs: [] });
        expect(it.stage().nav.sheet()).toMatchObject({ dir: '/w/shop', at: found });
        await close();
        it.stage().drop(was.id);
        it.stage().add(was);
        await it.settle();
      });
    });

    test('paste asks the browser, and says when that says no', async () => {
      const from = typed().length;
      phone.clip.text = 'bun test';
      await it.press('Paste');
      expect(typed().slice(from)).toBe('<paste>bun test</paste>');
      phone.clip.refuses = true;
      await it.press('Paste');
      expect(typed().slice(from)).toBe('<paste>bun test</paste>');
    });
  },
  { globals: phone.globals, media: ['(pointer: coarse)'] },
);

const card = browser();
card.load.fails = true;
card.fake.drawn = { cols: 112, rows: 30 };
describeStage(
  'terminal',
  (it) => {
    test('it is measured as it will be drawn, and not opened in another size before', async () => {
      await it.until(() => it.button('Open again') !== undefined);
      const el = it.page().find(PLACE);
      if (el === null) expect.unreachable('no place for the screen');
      // The room is there before xterm is.
      it.page().resize(el, { width: 600, height: 300 });
      card.load.fails = false;
      await it.press('Open again');
      await it.until(() => it.stage().sizes.length > 0);
      const widths = new Set(it.stage().sizes.map(({ cols }) => cols));
      expect([...widths]).toEqual([112]);
    });
  },
  { globals: card.globals },
);

const slow = browser();
const came = Promise.withResolvers<void>();
describeStage(
  'terminal',
  (it) => {
    /** The keys are in a sheet over the terminal, once its file is there. */
    const cover = async (): Promise<Element> => {
      it.stage().nav.open({ name: 'keys' });
      await it.until(() => it.page().find('dialog') !== null);
      const dialog = it.page().find('dialog') as unknown as HTMLElement;
      dialog.focus();
      return dialog;
    };

    test('what lay over a terminal that is still coming leaves it the keys', async () => {
      // As after a reload: a browser gives none to what lies under an open window.
      const field = () => it.page().find('[data-state] textarea');
      await it.until(() => field() !== null);
      await cover();
      it.stage().nav.close();
      await it.until(() => document.activeElement === (field() as unknown));
      came.resolve();
      await it.until(() => slow.fake.terminals.length === 1 && field() === null);
    });

    test('an Escape that Chrome only reports gives the terminal the keys at once', async () => {
      // The first key after a load: no page may refuse it, and `close` comes some letters later.
      const given = () => slow.fake.terminals[0]?.focused ?? 0;
      const dialog = await cover();
      const before = given();
      it.page().fire(dialog as never, 'cancel', { cancelable: false });
      await it.settle();
      expect(it.stage().nav.sheet()).toBeUndefined();
      expect(given()).toBeGreaterThan(before);
    });
  },
  {
    globals: {
      ...slow.globals,
      lolXterm: async () => {
        await came.promise;
        return slow.fake.module;
      },
    },
  },
);

const queued = browser();
describeStage(
  'task-queued',
  (it) => {
    const state = () => it.page().find('[data-state]')?.getAttribute('data-state');

    test('the terminal of a task that waits for its turn opens when that has come', async () => {
      it.stage().nav.go({ at: 'session', session: 'home/5', tab: 'term' });
      await it.until(() => queued.fake.terminals.length === 1);
      const el = it.page().find(PLACE);
      if (el === null) expect.unreachable('no place for the screen');
      it.page().resize(el, { width: 600, height: 300 });
      await it.until(() => it.stage().term('home/5') !== undefined);
      const opened = it.stage().sizes.length;
      // As the relay has it: it is asked, and says no.
      const code = 'not_started';
      it.stage().term('home/5')?.end({ code, message: 'It waits in the queue.' });
      await it.settle();
      expect(it.text('main')).toContain('It waits in the queue.');
      it.stage().set('home/5', { model: 'another' });
      await it.settle();
      expect([state(), it.stage().sizes.length]).toEqual(['ended', opened]);
      it.stage().set('home/5', { state: 'starting' });
      await it.settle();
      expect(state()).toBe('live');
      expect(it.stage().sizes.length).toBeGreaterThan(opened);
    });

    test('so does the one of a task that had ended, in a free place or after a wait for one', async () => {
      const gone = { code: 'not_running', message: 'Its terminal is gone.' };
      for (const way of [['starting'], ['queued', 'starting']] as const) {
        it.stage().term('home/5')?.end(gone);
        it.stage().set('home/5', { state: 'ended' });
        await it.settle();
        expect([state(), it.text('main').includes(gone.message)]).toEqual(['ended', true]);
        for (const next of way) {
          it.stage().set('home/5', { state: next });
          await it.settle();
          expect(state()).toBe(next === 'queued' ? 'ended' : 'live');
        }
      }
    });

    test('one that ended while its task goes on waits for a hand', async () => {
      it.stage().term('home/5')?.end({ code: 'busy', message: 'The server takes no more.' });
      for (const next of ['working', 'asking', 'done'] as const) {
        it.stage().set('home/5', { state: next });
        await it.settle();
        expect(state()).toBe('ended');
      }
      await it.press('Open again');
      expect(state()).toBe('live');
    });
  },
  { globals: queued.globals },
);
