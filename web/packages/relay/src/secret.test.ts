import { expect, test } from 'bun:test';
import { sealWith, Unsealable } from './secret';

const seal = sealWith('a secret that is long enough for this');

const refusal = (act: () => unknown): boolean => {
  try {
    act();
    return false;
  } catch (thrown) {
    return Unsealable.is(thrown);
  }
};

test('a value opens only with its own secret, in its own place, and whole', () => {
  const sealed = seal.seal('key:gh:1', 'PRIVATE');
  expect(
    refusal(() => sealWith('another secret of the same length').open('key:gh:1', sealed)),
  ).toBe(true);
  expect(refusal(() => seal.open('key:gh:2', sealed))).toBe(true);
  const changed = Uint8Array.from(sealed);
  changed[changed.length - 1] = (changed.at(-1) ?? 0) ^ 1;
  expect(refusal(() => seal.open('key:gh:1', changed))).toBe(true);
  expect(refusal(() => seal.open('key:gh:1', sealed.subarray(0, 10)))).toBe(true);
  expect(refusal(() => seal.open('key:gh:1', new Uint8Array(40)))).toBe(true);
  expect(seal.open('key:gh:1', sealed)).toBe('PRIVATE');
});

test('the same value never looks the same, and shows nothing of itself', () => {
  const [a, b] = [seal.seal('p', 'PRIVATE'), seal.seal('p', 'PRIVATE')];
  expect(Buffer.from(a).equals(Buffer.from(b))).toBe(false);
  expect(Buffer.from(a).toString('latin1')).not.toContain('PRIVATE');
});
