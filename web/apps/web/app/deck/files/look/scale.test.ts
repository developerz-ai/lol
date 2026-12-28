import { expect, test } from '@ultimat3/testing';
import { scaleOf } from './scale';
import { aPage, El } from './testing/page';

const over = () => {
  const scroller = new El('div');
  const set: number[] = [];
  const scale = scaleOf({
    scroller: scroller as never,
    least: 0.25,
    most: 4,
    fitting: () => scroller.clientWidth / 800,
    set: (zoom) => void set.push(Math.round(zoom * 100) / 100),
    changed: () => undefined,
    percent: (share) => `${Math.round(share * 100)}%`,
  });
  return { scroller, set, scale };
};

test('as wide as the window, until somebody has another zoom, and again after "fit"', () => {
  using page = aPage();
  const { scroller, set, scale } = over();
  expect(scale.zoom.value()).toBe('50%');
  scroller.clientWidth = 200;
  page.resized();
  expect(scale.now()).toBe(0.25);
  scale.zoom.larger();
  scale.zoom.larger();
  scale.zoom.smaller();
  scroller.clientWidth = 800;
  page.resized();
  expect(set).toEqual([0.5, 0.25, 0.31, 0.39, 0.31]);
  scale.zoom.fit();
  expect(scale.now()).toBe(1);
  for (let i = 0; i < 9; i += 1) scale.zoom.larger();
  expect(scale.now()).toBe(4);
  scale.stop();
  expect(page.watching()).toBe(0);
});

test('the middle of what is read stays there, and at its top the first line', () => {
  using _ = aPage();
  const { scroller, scale } = over();
  scroller.scrollTop = 1000;
  scale.zoom.larger();
  expect(scroller.scrollTop).toBe((1000 + 150) * 1.25 - 150);
  scroller.scrollTop = 0;
  scale.zoom.larger();
  expect(scroller.scrollTop).toBe(0);
});

test('two fingers and a touchpad zoom; one finger and a wheel scroll', () => {
  using _ = aPage();
  const { scroller, scale } = over();
  const touch = (...xs: number[]) =>
    scroller.fire('touchmove', { touches: xs.map((clientX) => ({ clientX, clientY: 0 })) });
  expect(touch(10)).toBe(false);
  expect(touch(0, 100)).toBe(true);
  touch(0, 200);
  expect(scale.now()).toBe(1);
  scroller.fire('touchend');
  // Fingers put down anew are where they are.
  touch(0, 50);
  expect(scale.now()).toBe(1);
  expect(scroller.fire('wheel', { ctrlKey: false, deltaY: -50 })).toBe(false);
  expect(scale.now()).toBe(1);
  expect(scroller.fire('wheel', { ctrlKey: true, deltaY: -50 })).toBe(true);
  expect(scale.zoom.value()).toBe('165%');
  scale.stop();
  scroller.fire('wheel', { ctrlKey: true, deltaY: -50 });
  expect(scale.zoom.value()).toBe('165%');
});
