import { expect, test } from '@ultimat3/testing';
import { Lane } from './lane';

test('two at once and no more, in the order they came', async () => {
  const lane = new Lane();
  const began: number[] = [];
  const ends: (() => void)[] = [];
  const jobs = [1, 2, 3, 4].map((job) =>
    lane.run(async () => {
      began.push(job);
      await new Promise<void>((end) => ends.push(end));
    }),
  );
  await Bun.sleep(0);
  expect(began).toEqual([1, 2]);
  ends[1]?.();
  await Bun.sleep(0);
  expect(began).toEqual([1, 2, 3]);
  ends[0]?.();
  ends[2]?.();
  await Bun.sleep(0);
  ends[3]?.();
  await Promise.all(jobs);
  expect(began).toEqual([1, 2, 3, 4]);
});

test('one that fails gives its place to the next', async () => {
  const lane = new Lane();
  const fails = () => lane.run(() => Promise.reject(new RangeError('no')));
  const all = await Promise.allSettled([fails(), fails(), lane.run(async () => 'there')]);
  expect(all.map(({ status }) => status)).toEqual(['rejected', 'rejected', 'fulfilled']);
});

test('parts grow while they come easily, and shrink when a line has enough to do', async () => {
  let now = 0;
  const lane = new Lane(() => now);
  const part = (ms: number, bytes = lane.part) =>
    lane.timed(bytes, async () => {
      now += ms;
    });
  const first = lane.part;
  // A far server is not a slow line: only what is longer than the quickest one counts.
  await part(300);
  expect(lane.part).toBe(first * 2);
  for (let i = 0; i < 9; i += 1) await part(310);
  expect(lane.part).toBe(256 * 1024);
  await part(420);
  expect(lane.part).toBe(256 * 1024);
  await part(600);
  expect(lane.part).toBe(128 * 1024);
  for (let i = 0; i < 9; i += 1) await part(900);
  expect(lane.part).toBe(16 * 1024);
  // The small rest of a file says nothing of a large part.
  await part(300, 10);
  expect(lane.part).toBe(16 * 1024);
});
