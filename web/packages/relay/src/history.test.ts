import { expect, test } from 'bun:test';
import { History } from './history';
import { vitals } from './testing/host';

test('holds 20 minutes in 120 points, however often a box tells', () => {
  const history = new History();
  expect(history.list()).toEqual([]);
  const start = 1_800_000_000_000;
  for (let at = 0; at < 60 * 60_000; at += 2_000) history.add(vitals(start + at));
  const list = history.list();
  expect(list).toHaveLength(120);
  const [first, last] = [list[0]?.at ?? 0, list.at(-1)?.at ?? 0];
  expect(last - first).toBeLessThan(20 * 60_000);
  expect(last).toBe(start + 60 * 60_000 - 2_000);
});

test('ten seconds are one point, their mean; a clock set back adds nothing', () => {
  const history = new History();
  const at = (seconds: number, cpu: number, rx: number) =>
    history.add({ ...vitals(seconds * 1_000), cpu, net: { rx, tx: 1 } });
  at(0, 10, 0);
  at(2, 20, 300);
  at(4, 60, 0);
  expect(history.list()).toEqual([{ at: 4_000, cpu: 30, mem: 50, rx: 100, tx: 1 }]);
  at(20, 5, 0);
  at(9, 99, 9);
  expect(history.list().map(({ cpu }) => cpu)).toEqual([30, 5]);
  history.add({ ...vitals(40_000), mem: { used: 0, total: 0 } });
  expect(history.list().at(-1)?.mem).toBe(0);
  // Slow for a while: what is older than 20 minutes is gone, though there is room for it.
  history.add(vitals(21 * 60_000));
  expect(history.list()).toHaveLength(1);
});
