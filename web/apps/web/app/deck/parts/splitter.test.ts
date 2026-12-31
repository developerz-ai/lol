// The edge of a sidebar as a hand and as a keyboard moves it: both sidebars have the same one.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';
import { BESIDE, LARGE, ROOMY } from './media';

const LEFT = '[aria-label="Width of the left sidebar"]';
const RIGHT = '[aria-label="Width of the right sidebar"]';

describeStage(
  'task-works',
  (it) => {
    const wide = (edge: string) => Number(it.page().find(edge)?.getAttribute('aria-valuenow'));
    const style = (selector: string) => it.page().find(selector)?.getAttribute('style');
    const kept = () => JSON.parse(it.kept.get('lol.side') ?? '{}');
    /** The hand: the pixels it is at. Its part is so many pixels wide on the page. */
    const hand = async (edge: string, type: string, clientX = 0, part = 0, button = 0) => {
      const held = { setPointerCapture: () => undefined };
      it.page().fire(edge, type, {
        ...{ button, clientX, pointerId: 1 },
        currentTarget: {
          ...held,
          parentElement: { getBoundingClientRect: () => ({ width: part }) },
        },
      });
      await it.settle();
    };

    test('a pull away from its side makes it wider, and it is kept when the hand lets go', async () => {
      await it.until(() => it.page().find(RIGHT) !== null);
      expect([wide(LEFT), wide(RIGHT)]).toEqual([17, 15]);
      await hand(LEFT, 'pointerdown', 264);
      await hand(LEFT, 'pointermove', 296);
      await hand(LEFT, 'pointermove', 312);
      // 48 pixels are 3 rem: 16.5 and 3.
      expect(style('aside')).toContain('19.5rem');
      expect(kept().left).toBeUndefined();
      await hand(LEFT, 'pointerup');
      expect(kept().left).toBe(19.5);
      await hand(RIGHT, 'pointerdown', 1000);
      await hand(RIGHT, 'pointermove', 1032);
      await hand(RIGHT, 'pointerup');
      expect(kept().right).toBe(13);
      // What the pointer does afterwards is nobody's.
      await hand(RIGHT, 'pointermove', 500);
      expect(kept().right).toBe(13);
    });

    test('it goes no further than it may', async () => {
      await hand(LEFT, 'pointerdown', 300);
      await hand(LEFT, 'pointermove', 3000);
      await hand(LEFT, 'pointerup');
      expect(kept().left).toBe(30);
      await hand(RIGHT, 'pointerdown', 300);
      await hand(RIGHT, 'pointermove', 3000);
      await hand(RIGHT, 'pointerup');
      expect(kept().right).toBe(11);
    });

    test('a drag that is cut off stays where the hand was: the browser says 0 then', async () => {
      await hand(LEFT, 'pointerdown', 480);
      await hand(LEFT, 'pointermove', 400);
      await hand(LEFT, 'pointercancel', 0);
      expect(kept().left).toBe(25);
    });

    test('on a small window it is as wide as it is seen, and not as it was asked for', async () => {
      // 25 rem were kept, and the window leaves it 20.
      await hand(LEFT, 'pointerdown', 320, 320);
      await hand(LEFT, 'pointermove', 304, 320);
      await hand(LEFT, 'pointerup');
      expect(kept().left).toBe(19);
    });

    test('a press alone changes nothing, nor does another button', async () => {
      await hand(LEFT, 'pointerdown', 300);
      await hand(LEFT, 'pointermove', 300);
      await hand(LEFT, 'pointerup', 300);
      await hand(LEFT, 'pointerdown', 300, 0, 2);
      await hand(LEFT, 'pointermove', 500);
      expect(kept().left).toBe(19);
      // The terminal keeps the keys, and no text is marked on the way.
      let stopped = 0;
      it.page().fire(LEFT, 'mousedown', { preventDefault: () => (stopped += 1) });
      expect(stopped).toBe(1);
    });

    test('the arrows move it to the side they point to, with Alt they are the browser’s', async () => {
      expect(await it.key(LEFT, 'ArrowRight')).toBe(true);
      expect(kept().left).toBe(20);
      await it.key(RIGHT, 'ArrowLeft');
      expect(kept().right).toBe(12);
      expect(await it.key(LEFT, 'ArrowRight', { altKey: true })).toBe(false);
      expect(await it.key(LEFT, 'ArrowUp')).toBe(false);
      expect(kept().left).toBe(20);
    });

    test('where one reads from right to left the sides are turned', async () => {
      const page = document.documentElement;
      page.dir = 'rtl';
      await it.key(LEFT, 'ArrowRight');
      expect(kept().left).toBe(19);
      await it.key(RIGHT, 'ArrowLeft');
      expect(kept().right).toBe(11);
      page.dir = '';
    });

    test('two presses put it back, and folded to icons it has no edge to pull', async () => {
      it.page().fire(LEFT, 'dblclick');
      it.page().fire(RIGHT, 'dblclick');
      await it.settle();
      expect([kept().left, kept().right]).toEqual([undefined, undefined]);
      expect([wide(LEFT), wide(RIGHT)]).toEqual([17, 15]);
      await it.press('Fold the sidebar');
      expect(it.page().find(LEFT)).toBeNull();
      await it.press('Show the sidebar');
    });
  },
  {
    media: [ROOMY, BESIDE],
    globals: { getComputedStyle: () => ({ fontSize: '16px' }) },
  },
);

describeStage(
  'fleet',
  (it) => {
    test('a large window gives it more from the start', async () => {
      await it.settle();
      expect(it.page().find('aside')?.getAttribute('style')).toContain('18.5rem');
      expect(it.page().find(RIGHT)).toBeNull();
    });
  },
  { media: [ROOMY, BESIDE, LARGE] },
);
