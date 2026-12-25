// The terminal and its tabs as a browser runs them, over xterm without a screen.
import { expect, test } from '@ultimat3/testing';
import { fakeXterm } from '../../../test/fake-xterm';
import { describeStage } from '../../../test/stage';

const SHELL = 'home/6';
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

    test('the tabs: agent, terminal, the shells; one that was opened stays', async () => {
      await it.press('Agent');
      expect(it.stage().nav.place()).toEqual({ at: 'session', session: 'home/1' });
      await it.press('Shell');
      expect(it.stage().nav.place()).toMatchObject({ tab: SHELL });
      await it.until(() => desk.fake.terminals.length === 2);
      await it.press('Terminal');
      // The same one, not another.
      expect(desk.fake.terminals).toHaveLength(2);
      expect(desk.fake.terminals.map(({ disposed }) => disposed)).toEqual([false, false]);
      expect(desk.load.asked).toBe(3);
    });

    test('+ opens a shell in the same folder, and one that is refused says why', async () => {
      it.stage().answer('session.start', () => {
        throw it.stage().refuse({ code: 'offline', message: 'box-1 does not answer.' });
      });
      await it.press('Open a shell here');
      expect(it.text()).toContain('box-1 does not answer.');
      const task = it.stage().deck.session('home/1');
      expect(it.asked('session.start')).toEqual([
        { box: 'home/box-1', dir: task?.dir, kind: 'shell', beside: 'home/1' },
      ]);
      const shell = it.stage().deck.session(SHELL);
      it.stage().answer('session.start', () => {
        const made = { ...shell, id: 'home/99' } as NonNullable<typeof shell>;
        it.stage().add(made);
        return made;
      });
      await it.press('Open a shell here');
      await it.until(() => it.stage().nav.place().at === 'session');
      expect(it.stage().nav.place()).toMatchObject({ tab: 'home/99' });
      expect(it.text('main')).toContain('Shell 2');
    });

    test('closing a shell goes to the one beside it; a refused close changes nothing', async () => {
      it.stage().answer('session.close', () => {
        throw it.stage().refuse({ code: 'offline', message: 'It is gone.' });
      });
      await it.press('Close Shell 2');
      expect(it.asked('session.close')).toEqual([]);
      await it.press('Close the terminal');
      expect(it.text('dialog')).toContain('It is gone.');
      expect(it.stage().nav.place()).toMatchObject({ tab: 'home/99' });
      it.stage().answer('session.close', ({ session }) => {
        it.stage().drop(session);
        return null;
      });
      await it.press('Close the terminal');
      expect(it.stage().nav.place()).toMatchObject({ tab: SHELL });
      expect(it.text('main')).not.toContain('Shell 2');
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
      for (const key of ['Escape', 'Tab', '|', '~']) await it.press(key);
      expect(typed()).toBe('\x1b\t|~');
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
