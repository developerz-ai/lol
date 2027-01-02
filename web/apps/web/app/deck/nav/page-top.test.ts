import { expect, test } from 'bun:test';
import { createPageTop } from './page-top';

/** A box as high as what is in it lets it scroll; the clock goes by hand. */
const aBox = () => {
  const heard = new Set<() => void>();
  const waits = new Set<() => void>();
  let [top, most] = [0, 0];
  const box = {
    get scrollTop() {
      return top;
    },
    set scrollTop(next: number) {
      top = Math.min(Math.max(0, next), most);
    },
    addEventListener: (_: string, fn: () => void) => void heard.add(fn),
    removeEventListener: (_: string, fn: () => void) => void heard.delete(fn),
  } as unknown as HTMLElement;
  const scrolled = (): void => {
    for (const fn of heard) fn();
  };
  const pages = createPageTop(box, (fn) => {
    waits.add(fn);
    return () => void waits.delete(fn);
  });
  return {
    box,
    pages,
    heard,
    waits,
    /** The page that is drawn now lets it scroll so far. */
    holds: (next: number): void => {
      most = next;
      box.scrollTop = top;
    },
    byHand: (next: number): void => {
      box.scrollTop = next;
      scrolled();
    },
    scrolled,
    tick: (): void => {
      const [next] = waits;
      if (next === undefined) return;
      waits.delete(next);
      next();
    },
  };
};

test('a new page begins at its top, and the way back leads to where one was', () => {
  const { box, pages, holds, byHand, scrolled } = aBox();
  pages.show('list');
  holds(3000);
  byHand(1900);
  pages.show('server');
  expect(box.scrollTop).toBe(0);
  holds(400);
  scrolled();
  byHand(120);
  holds(3000);
  pages.show('list');
  expect(box.scrollTop).toBe(1900);
  pages.show('server');
  expect(box.scrollTop).toBe(120);
});

test('a page that nobody comes back to begins at its top each time', () => {
  const { box, pages, holds, byHand } = aBox();
  holds(3000);
  pages.show(undefined);
  byHand(500);
  pages.show('list');
  expect(box.scrollTop).toBe(0);
  pages.show(undefined);
  expect(box.scrollTop).toBe(0);
});

test('a list that comes late is waited for, and what it shows meanwhile is not kept', () => {
  const { box, pages, holds, byHand, scrolled, tick, waits } = aBox();
  pages.show('list');
  holds(3000);
  byHand(1900);
  pages.show('server');
  holds(200);
  pages.show('list');
  expect(box.scrollTop).toBe(200);
  scrolled();
  holds(900);
  tick();
  expect(box.scrollTop).toBe(900);
  scrolled();
  holds(3000);
  tick();
  expect(box.scrollTop).toBe(1900);
  expect(waits.size).toBe(0);
});

test('it is not waited for when somebody has gone on, nor for ever', () => {
  const { box, pages, holds, byHand, tick, waits } = aBox();
  pages.show('list');
  holds(3000);
  byHand(1900);
  pages.show('server');
  holds(200);
  pages.show('list');
  byHand(50);
  expect(waits.size).toBe(0);
  holds(3000);
  tick();
  expect(box.scrollTop).toBe(50);

  byHand(1900);
  pages.show('server');
  holds(200);
  pages.show('list');
  for (let at = 0; at < 100; at++) tick();
  expect(waits.size).toBe(0);
  holds(3000);
  expect(box.scrollTop).toBe(200);
});

test('with the page goes all that waits and listens', () => {
  const { pages, holds, byHand, heard, waits } = aBox();
  pages.show('list');
  holds(3000);
  byHand(1900);
  pages.show('server');
  holds(200);
  pages.show('list');
  pages.stop();
  expect([heard.size, waits.size]).toEqual([0, 0]);
});
