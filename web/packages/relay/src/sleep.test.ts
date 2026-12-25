import { expect, test } from 'bun:test';
import { sleepUntil } from './sleep';

test('ends with its time, with the signal, or at once when that was given before', async () => {
  const abort = new AbortController();
  await sleepUntil(1, abort.signal);
  let over = false;
  const long = sleepUntil(60_000, abort.signal).then(() => {
    over = true;
  });
  await Bun.sleep(1);
  expect(over).toBe(false);
  abort.abort();
  await long;
  await sleepUntil(60_000, abort.signal);
});
