import { expect, test } from 'bun:test';
import { createScroller, type ScrollRow } from './scroller';
import { scrollsOf } from './scrolls';

/** A page 256 high: 90 of head and tabs, the transcript, and 100 to write in. Rows of 100. */
const low = (count: number) => {
  let top = 0;
  const it = { isLow: true, isShown: true, rows: count };
  const page = {
    clientHeight: 256,
    get scrollHeight() {
      return Math.max(256, it.isShown ? 90 + it.rows * 100 + 100 : 300);
    },
    get scrollTop() {
      return top;
    },
    set scrollTop(next) {
      top = Math.max(0, Math.min(next, page.scrollHeight - 256));
    },
    getBoundingClientRect: () => ({ top: 40 }),
  };
  let own = 0;
  const box = {
    get clientHeight() {
      if (!it.isShown) return 0;
      return it.isLow ? it.rows * 100 : 66;
    },
    get scrollHeight() {
      return it.rows * 100;
    },
    get scrollTop() {
      return own;
    },
    set scrollTop(next) {
      if (!it.isLow) own = Math.max(0, Math.min(next, it.rows * 100 - 66));
    },
    getBoundingClientRect: () => ({ top: 40 + 90 - top }),
  };
  const rows = (): readonly ScrollRow[] =>
    Array.from({ length: it.rows }, (_, at) => row[at] as ScrollRow);
  const row = Array.from({ length: 50 }, (_, at) => ({
    ...{ offsetTop: at * 100, offsetHeight: 100, isConnected: true },
  }));
  const scrolls = scrollsOf(box as never, page as never, () => !it.isLow);
  scrolls.look();
  const scroller = createScroller(scrolls, rows);
  return { it, page, box, scrolls, scroller };
};

test('in a low window the page is scrolled to the end of it, and stays with what is read', () => {
  const { it, page, scroller } = low(20);
  scroller.settle();
  // All of the page: the line one writes in is the end of it.
  expect(page.scrollTop).toBe(90 + 2000 + 100 - 256);
  it.rows += 2;
  scroller.settle();
  expect(page.scrollTop).toBe(90 + 2200 + 100 - 256);
  page.scrollTop = 90 + 830;
  scroller.moved();
  expect(scroller.pinned()).toBe(false);
  it.rows += 3;
  scroller.settle();
  expect(page.scrollTop).toBe(90 + 830);
});

test('a terminal is shown meanwhile: the page is its, and back again one reads on', () => {
  const { it, page, scrolls, scroller } = low(20);
  scroller.settle();
  page.scrollTop = 90 + 830;
  scroller.moved();
  it.isShown = false;
  expect([scrolls.look(), scrolls.isAway()]).toEqual([false, true]);
  page.scrollTop = 12;
  it.isShown = true;
  expect([scrolls.look(), scrolls.isAway()]).toEqual([true, false]);
  scroller.returned();
  scroller.settle();
  expect(page.scrollTop).toBe(90 + 830);
});

test('a phone that is turned upright goes on in the box, at the same place', () => {
  const { it, page, box, scrolls, scroller } = low(20);
  scroller.settle();
  page.scrollTop = 90 + 830;
  scroller.moved();
  it.isLow = false;
  expect(scrolls.look()).toBe(true);
  scroller.returned();
  scroller.settle();
  expect(box.scrollTop).toBe(830);
  expect(scrolls.look()).toBe(false);
  it.isLow = true;
  expect(scrolls.look()).toBe(true);
});
