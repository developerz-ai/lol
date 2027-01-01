import { expect, test } from 'bun:test';
import { HeldPassword } from './password';

const [password, accept] = ['pa55', 'SHA256:a'];

test('a password goes with its own attempt, and once more with the yes after it', () => {
  using held = Object.assign(new HeldPassword(), { [Symbol.dispose]: () => held.drop() });
  expect(held.with({ password })).toEqual({ password });
  expect(held.with({ accept })).toEqual({ accept, password });
  // A try without a yes is no use for it, and then it is gone.
  expect(held.with({})).toEqual({});
  expect(held.with({ accept })).toEqual({ accept });
});

test('it does not wait for long, nor once it is dropped', async () => {
  const held = new HeldPassword(5);
  held.with({ password });
  await Bun.sleep(50);
  expect(held.with({ accept })).toEqual({ accept });
  held.with({ password });
  held.drop();
  expect(held.with({ accept })).toEqual({ accept });
});
