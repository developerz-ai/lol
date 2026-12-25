import { expect, test } from 'bun:test';
import { caught } from './testing/caught';
import { turns } from './turns';

test('so many run at once, one that fails gives its place on, and `first` does not queue', async () => {
  const turn = turns(2);
  const order: string[] = [];
  const makeGate = () => Promise.withResolvers<void>();
  const gates = new Map<string, ReturnType<typeof makeGate>>();
  const job = (name: string, now?: 'first') => {
    const gate = makeGate();
    gates.set(name, gate);
    return turn(async () => {
      order.push(name);
      await gate.promise;
      return name;
    }, now);
  };
  const [a, b, c, d] = [job('a'), job('b'), job('c'), job('d', 'first')];
  await Bun.sleep(0);
  expect(order).toEqual(['a', 'b']);
  const failed = caught(() => a);
  gates.get('a')?.reject(new TypeError('no'));
  expect((await failed).code).toBe('fault');
  await Bun.sleep(0);
  expect(order).toEqual(['a', 'b', 'd']);
  for (const gate of gates.values()) gate.resolve();
  expect(await Promise.all([b, c, d])).toEqual(['b', 'c', 'd']);
  expect(await turn(async () => 'e')).toBe('e');
});
