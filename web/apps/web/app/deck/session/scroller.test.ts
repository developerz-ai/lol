import { describe, expect, test } from 'bun:test';
import { createScroller, type ScrollBox, type ScrollRow } from './scroller';

/** Blocks of given heights in a box of 500, laid out as a browser would. */
const page = (heights: readonly number[]) => {
  interface Row extends ScrollRow {
    height: number;
    there: boolean;
  }
  const make = (height: number): Row => ({
    height,
    there: true,
    get offsetTop() {
      const at = rows.indexOf(this);
      return rows.slice(0, at).reduce((sum, row) => sum + row.height, 0);
    },
    get offsetHeight() {
      return this.height;
    },
    get isConnected() {
      return this.there;
    },
  });
  let rows: Row[] = heights.map(make);
  let top = 0;
  const element: ScrollBox = {
    get scrollTop() {
      return top;
    },
    set scrollTop(value) {
      top = Math.max(0, Math.min(value, element.scrollHeight - 500));
    },
    clientHeight: 500,
    get scrollHeight() {
      return Math.max(
        500,
        rows.reduce((sum, row) => sum + row.height, 0),
      );
    },
  };
  return {
    element,
    rows: () => rows,
    before: (more: readonly number[]) => {
      rows = [...more.map(make), ...rows];
    },
    after: (more: readonly number[]) => {
      rows = [...rows, ...more.map(make)];
    },
    drop: (count: number) => {
      for (const row of rows.slice(0, count)) row.there = false;
      rows = rows.slice(count);
    },
  };
};
const tens = (count: number): readonly number[] => Array.from({ length: count }, () => 100);

describe('a scroller', () => {
  test('follows the end while more comes', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    expect(it.element.scrollTop).toBe(1500);
    it.after([300, 40]);
    scroller.settle();
    expect(it.element.scrollTop).toBe(1840);
    expect(scroller.pinned()).toBe(true);
  });

  test('stays with the block that is read, whatever comes before, after or changes above', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    it.element.scrollTop = 830;
    scroller.moved();
    expect(scroller.pinned()).toBe(false);
    it.after(tens(3));
    scroller.settle();
    expect(it.element.scrollTop).toBe(830);
    it.before([70, 70, 70]);
    scroller.settle();
    expect(it.element.scrollTop).toBe(1040);
    const [above] = it.rows();
    if (above !== undefined) above.height = 270;
    scroller.settle();
    expect(it.element.scrollTop).toBe(1240);
  });

  test('does not lose what was scrolled when a page comes before the browser says so', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    // From the end, and from the middle.
    it.element.scrollTop = 1100;
    it.after(tens(1));
    scroller.settle();
    expect(scroller.pinned()).toBe(false);
    expect(it.element.scrollTop).toBe(1100);
    it.element.scrollTop = 700;
    it.before([500]);
    scroller.settle();
    expect(it.element.scrollTop).toBe(1200);
    it.element.scrollTop = 1000;
    it.drop(1);
    it.before(tens(6));
    scroller.settle();
    expect(it.element.scrollTop).toBe(1100);
  });

  test('keeps its distance to the end when that block is gone', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    it.element.scrollTop = 50;
    scroller.moved();
    it.drop(2);
    it.before([500]);
    scroller.settle();
    expect(it.element.scrollTop).toBe(350);
  });

  test('a run that ends shows its report from the head on, once', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    it.after([900]);
    const report = () => ({ key: 'end', row: it.rows().at(-1) as ScrollRow });
    scroller.settle(report());
    expect(it.element.scrollTop).toBe(1988);
    expect(scroller.pinned()).toBe(false);
    // Reading on is the reader's.
    it.element.scrollTop = 2200;
    scroller.moved();
    scroller.settle(report());
    expect(it.element.scrollTop).toBe(2200);
  });

  test('a report that fits leaves the reader at the end', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    it.after([200]);
    scroller.settle({ key: 'end', row: it.rows().at(-1) as ScrollRow });
    expect(it.element.scrollTop).toBe(1700);
    expect(scroller.pinned()).toBe(true);
  });

  test('one tap leads back to the end, from anywhere', () => {
    const it = page(tens(20));
    const scroller = createScroller(it.element, it.rows);
    scroller.settle();
    it.element.scrollTop = 300;
    scroller.moved();
    scroller.toEnd();
    expect(it.element.scrollTop).toBe(1500);
    it.after(tens(1));
    scroller.settle();
    expect(it.element.scrollTop).toBe(1600);
  });

  test('nothing drawn is nothing to hold', () => {
    const it = page([]);
    const scroller = createScroller(it.element, it.rows);
    scroller.moved();
    scroller.settle();
    expect(it.element.scrollTop).toBe(0);
  });
});
