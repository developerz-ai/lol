// Whose the letters are. Between two places that take text there is no moment in which they belong
// to nobody, or a word that was meant for a task would run in a shell, or open sheets.
import { describe, expect, test } from '@ultimat3/testing';
import { browser } from '../../../test/browser';
import { describeStage } from '../../../test/stage';
import { ROOMY } from '../parts/media';
import type { Sheet } from './place';

const HTOP = 'home/9';

const desk = browser();
describeStage(
  'shells',
  (it) => {
    const sheet = () => it.stage().nav.sheet()?.name;
    const words = () => (it.page().find('dialog textarea') as { value?: string } | null)?.value;
    const hash = () => JSON.stringify(it.stage().nav.place());
    /** A server that takes its time: answers when it is told to. */
    const slow = () => {
      const { promise, resolve } = Promise.withResolvers<void>();
      const usual = it.stage().usual('session.start');
      it.stage().answer('session.start', async (input, at) => {
        await promise;
        it.stage().answer('session.start', usual);
        return usual(input, at);
      });
      return resolve;
    };
    const shells = () => it.stage().deck.sessionIds('home/box-2').length;

    test('a terminal that arrives does not take the sheet somebody writes in', async () => {
      await it.until(() => desk.fake.terminals.length === 1);
      const [place, before] = [hash(), shells()];
      const arrive = slow();
      desk.hold('T');
      await it.settle();
      desk.hold('N');
      await it.until(() => sheet() === 'start' && it.page().find('dialog textarea') !== null);
      await it.type('dialog textarea', 'remove the old');
      arrive();
      await it.until(() => shells() === before + 1);
      expect([sheet(), words(), hash()]).toEqual(['start', 'remove the old', place]);
    });

    test('no key of the page takes it either, and none goes to the browser', async () => {
      const [place, asked] = [hash(), it.asked('session.start').length];
      const field = it.page().find('dialog textarea');
      for (const key of ['T', 'N']) expect(desk.hold(key).defaultPrevented).toBe(true);
      await it.settle();
      expect(it.page().find('dialog textarea')).toBe(field);
      expect([sheet(), words(), hash()]).toEqual(['start', 'remove the old', place]);
      expect(it.asked('session.start')).toHaveLength(asked);
    });

    test('nor does the shell under it that ends', async () => {
      it.stage().term(HTOP)?.end(undefined, 0);
      await it.settle();
      expect([sheet(), words()]).toEqual(['start', 'remove the old']);
      for (const shell of it.stage().deck.sessionIds('home/box-2')) {
        if (it.stage().deck.session(shell)?.kind === 'shell') it.stage().drop(shell);
      }
      await it.settle();
      // The last one: the page has nothing left, and still waits for the sheet.
      expect([sheet(), words()]).toEqual(['start', 'remove the old']);
      it.stage().nav.close();
      await it.settle();
      await it.until(() => it.stage().nav.place().at === 'fleet');
    });

    test('somebody who went on meanwhile is not called back', async () => {
      it.stage().nav.go({ at: 'box', box: 'home/box-2' });
      await it.settle();
      const arrive = slow();
      desk.hold('T');
      await it.settle();
      it.stage().nav.go({ at: 'box', box: 'home/box-1' });
      const before = shells();
      arrive();
      await it.until(() => shells() === before + 1);
      expect(it.stage().nav.place()).toEqual({ at: 'box', box: 'home/box-1' });
    });

    test('from the picker the keys go to the terminal that was picked, from the first on', async () => {
      it.stage().nav.go({ at: 'fleet' });
      await it.settle();
      const arrive = slow();
      desk.hold('T');
      await it.until(() => it.page().find('dialog input') !== null);
      await it.type('dialog input', 'box-2');
      await it.key('dialog input', 'Enter');
      expect(sheet()).toBeUndefined();
      const field = document.activeElement as unknown as { nodeName: string };
      expect(field.nodeName).toBe('TEXTAREA');
      await it.type('textarea', 'ls\n');
      arrive();
      await it.until(() => it.stage().nav.place().at === 'session');
      await it.until(() => desk.fake.terminals.length > 1);
      for (const at of it.page().all('[data-state] > div')) {
        it.page().resize(at, { width: 600, height: 300 });
      }
      await it.until(() => it.stage().typed.length > 0);
      expect(it.stage().typed).toEqual(['ls\r']);
    });

    test('with a terminal in front a letter without an owner is its, and no shortcut', async () => {
      const { focused = 0 } = desk.fake.terminals.at(-1) ?? {};
      for (const key of ['n', 'h', 't', '?', 'Enter']) expect(desk.press(key)).toBe(false);
      await it.settle();
      expect(sheet()).toBeUndefined();
      expect(it.stage().nav.place().at).toBe('session');
      expect(desk.fake.terminals.at(-1)?.focused).toBe(focused + 5);
    });

    test('so is one on a button that has the focus, but not what presses it', async () => {
      const paper = desk.fake.terminals.at(-1);
      const { focused = 0 } = paper ?? {};
      const button = document.createElement('button');
      for (const key of ['n', 'h', 't', '?']) expect(desk.press(key, button)).toBe(false);
      expect(paper?.focused).toBe(focused + 4);
      for (const key of ['Enter', ' ']) expect(desk.press(key, button)).toBe(false);
      expect(paper?.focused).toBe(focused + 4);
      await it.settle();
      expect(sheet()).toBeUndefined();
      expect(it.stage().nav.place().at).toBe('session');
    });

    describe('shut by Escape, a sheet is told of it only a turn later', () => {
      /** Does something in between. */
      const onceShut = async (of: Sheet, run: () => void) => {
        it.stage().nav.open(of);
        await it.until(() => it.page().find('dialog') !== null);
        const dialog = it.page().find('dialog') as unknown as HTMLDialogElement;
        const usual = document.querySelector;
        document.querySelector = (selector: string) =>
          (dialog.parentNode as Element).querySelectorAll(selector)[0] ?? null;
        try {
          expect(desk.press('l')).toBe(true);
          dialog.close();
          run();
        } finally {
          document.querySelector = usual;
        }
      };

      test('a letter is the terminal’s by then', async () => {
        const { focused = 0 } = desk.fake.terminals.at(-1) ?? {};
        await onceShut({ name: 'keys' }, () => {
          expect(desk.press('l')).toBe(false);
          expect(sheet()).toBe('keys');
        });
        expect(desk.fake.terminals.at(-1)?.focused).toBe(focused + 1);
        await it.until(() => sheet() === undefined);
      });

      for (const of of [{ name: 'start', text: 'the old one' }, { name: 'switch' }] as const) {
        test(`a shortcut opens the next one, and that stays: after "${of.name}"`, async () => {
          await onceShut(of, () => expect(desk.hold('N').defaultPrevented).toBe(true));
          await it.settle();
          await it.until(() => it.page().find('dialog textarea') !== null);
          expect([sheet(), words() === 'the old one']).toEqual(['start', false]);
          it.stage().nav.close();
          await it.settle();
          expect(sheet()).toBeUndefined();
        });
      }
    });

    test('in the middle of a line the rest is its too, but not of a line meant for a sheet', async () => {
      const paper = desk.fake.terminals.at(-1);
      const at = performance.now() + 1000;
      const field = document.createElement('textarea');
      (it.page().find('[data-pane]') as unknown as HTMLElement).appendChild(field);
      desk.press('l', field, at);
      field.remove();
      const { focused = 0 } = paper ?? {};
      // A click beside it, and on.
      desk.press('s', undefined, at + 100);
      expect(paper?.focused).toBe(focused + 1);
      desk.press('o', document.createElement('textarea'), at + 200);
      desk.press('n', undefined, at + 300);
      expect(paper?.focused).toBe(focused + 1);
      await it.settle();
      expect(sheet()).toBeUndefined();
    });

    test('while one is on its way, and in the middle of a word, a letter opens nothing', async () => {
      it.stage().nav.go({ at: 'box', box: 'home/box-2' });
      await it.settle();
      const arrive = slow();
      desk.hold('T');
      await it.settle();
      const asked = it.asked('session.start').length;
      const now = performance.now() + 5000;
      desk.press('n', undefined, now);
      await it.settle();
      expect(sheet()).toBeUndefined();
      it.stage().nav.go({ at: 'fleet' });
      arrive();
      await it.settle();
      // A field that goes away under the word.
      desk.press('o', document.createElement('textarea'), now + 1000);
      desk.press('n', undefined, now + 1200);
      desk.press('n', undefined, now + 2100);
      await it.settle();
      expect(sheet()).toBeUndefined();
      expect(it.asked('session.start')).toHaveLength(asked);
      desk.press('n', undefined, now + 3200);
      await it.until(() => sheet() === 'start');
    });
  },
  { globals: desk.globals, media: [ROOMY] },
);
