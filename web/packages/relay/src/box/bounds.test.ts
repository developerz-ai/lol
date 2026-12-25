import { expect, test } from 'bun:test';
import { makeBudget, makeSlots, once, shareOf } from './bounds';

test('a budget that is used up says how long until there is some again', () => {
  let now = 0;
  const budget = makeBudget(100, 10, () => now);
  expect(budget.take(100)).toBe(0);
  expect(budget.take(20)).toBe(2000);
  now += 1000;
  expect(budget.take(0)).toBe(1000);
  now += 60_000;
  // It fills up to where it began, not further.
  expect(budget.take(101)).toBe(100);
});

/** Work that ends when it is told to. */
const works = () => {
  const open: { end: () => void; fail: () => void }[] = [];
  return {
    open,
    work: () =>
      new Promise<void>((resolve, reject) => {
        open.push({ end: resolve, fail: () => reject(new TypeError('it failed')) });
      }),
  };
};
const settle = () => new Promise((resolve) => setImmediate(resolve));

test('so many at a time, the next in a row, and a row that is full says no', async () => {
  const { open, work } = works();
  const slots = makeSlots(2, 2);
  const all = [1, 2, 3, 4].map(() => slots.use(work));
  await settle();
  expect(open).toHaveLength(2);
  await expect(slots.use(work)).rejects.toThrow('Too much');
  // One that fails gives its place on as well.
  open[0]?.fail();
  await expect(all[0]).rejects.toThrow('it failed');
  await settle();
  expect(open).toHaveLength(3);
  open[1]?.end();
  open[2]?.end();
  await settle();
  open[3]?.end();
  await Promise.all(all.slice(1));
  const after = slots.use(work);
  await settle();
  open[4]?.end();
  await after;
});

test('all boxes of one member have one bound, and another member has their own', async () => {
  const { open, work } = works();
  const boxes = [shareOf('ann'), shareOf('ann'), shareOf('ann')];
  const all = boxes.flatMap((box) => [1, 2, 3, 4].map(() => box.use(work)));
  await settle();
  expect(open).toHaveLength(6);
  const bob = shareOf('bob');
  all.push(bob.use(work));
  await settle();
  expect(open).toHaveLength(7);
  for (let done = 0; done < all.length; done++) {
    open[done]?.end();
    await settle();
  }
  await Promise.all(all);
  for (const each of [...boxes, bob]) each.leave();
});

test('who asks while it runs gets the same answer, and the next one a new one', async () => {
  let runs = 0;
  const ask = once(async () => {
    runs += 1;
    await settle();
    return runs;
  });
  expect(await Promise.all([ask(), ask(), ask()])).toEqual([1, 1, 1]);
  expect(await ask()).toBe(2);
});

test('what is followed and kept counts for all boxes of a member, and goes with the box', () => {
  const [one, two] = [shareOf('ann'), shareOf('ann')];
  const places = Array.from({ length: 20 }, (_, i) => (i % 2 === 0 ? one : two).follow());
  expect(places).not.toContain(null);
  expect(one.follow()).toBeNull();
  expect(shareOf('bob').follow()).not.toBeNull();
  places[0]?.();
  places[0]?.(); // a second time gives nothing more
  expect(two.follow()).not.toBeNull();
  expect(two.follow()).toBeNull();

  expect(one.keep(15 * 1024 * 1024)).toBe(true);
  expect(two.keep(2 * 1024 * 1024)).toBe(false);
  one.leave();
  expect(two.follow()).not.toBeNull();
  expect(two.keep(2 * 1024 * 1024)).toBe(true);
  expect(two.keep(-1024 * 1024)).toBe(true);
  two.leave();
  expect(two.follow()).toBeNull();
  expect(two.keep(1)).toBe(false);
});

test('one box has its own budget for events, and all of a member one more', () => {
  const MB = 1024 * 1024;
  const boxes = Array.from({ length: 5 }, () => shareOf('ann'));
  expect(boxes.map((box) => box.events.take(4 * MB) > 0)).toEqual([
    false,
    false,
    false,
    false,
    true,
  ]);
  const bob = shareOf('bob');
  expect(bob.events.take(4 * MB)).toBe(0);
  expect(bob.events.take(MB)).toBeGreaterThan(1000);
  for (const each of [...boxes, bob]) each.leave();
});
