import { expect, test } from 'bun:test';
import { makeGate } from './gate';

test('after three failures nobody gets to the server for ten minutes', async () => {
  let now = 0;
  const gate = makeGate(() => now);
  let dialed = 0;
  const wrong = () =>
    gate.pass('203.0.113.7 22', async (failed) => {
      dialed += 1;
      failed(1);
      return 'refused';
    });
  await wrong();
  now = 60_000;
  await wrong();
  await wrong();
  await expect(wrong()).rejects.toThrow('Signing in failed 3 times');
  expect(dialed).toBe(3);

  // Another server is not concerned.
  expect(await gate.pass('203.0.113.8 22', async () => 'in')).toBe('in');

  now = 10 * 60_000;
  await wrong();
  expect(dialed).toBe(4);
});

test('a server nobody waits for, and that nobody failed at of late, is forgotten', async () => {
  let now = 0;
  const gate = makeGate(() => now);
  for (let n = 0; n < 50; n += 1) await gate.pass(`203.0.113.${n} 22`, async () => 'in');
  expect(gate.size).toBe(0);
  for (let n = 0; n < 50; n += 1) await gate.pass(`203.0.113.${n} 22`, async (fail) => fail(1));
  expect(gate.size).toBe(50);
  now = 10 * 60_000;
  await gate.pass('203.0.113.99 22', async () => 'in');
  expect(gate.size).toBe(0);
});

test('one attempt at a time per server, also after one that threw', async () => {
  const gate = makeGate(() => 0);
  const order: string[] = [];
  const first = Promise.withResolvers<void>();
  const one = gate.pass('a', async () => {
    order.push('one starts');
    await first.promise;
    order.push('one ends');
    throw new DOMException('cut');
  });
  const two = gate.pass('a', async () => void order.push('two'));
  await gate.pass('b', async () => void order.push('b'));
  first.resolve();
  await expect(one).rejects.toThrow('cut');
  await two;
  expect(order).toEqual(['one starts', 'b', 'one ends', 'two']);
});
