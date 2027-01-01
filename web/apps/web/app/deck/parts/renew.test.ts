import { expect, test } from 'bun:test';
import { createRenew } from './renew';

/** A tab: what it keeps outlives the page, which is another one each time it is opened. */
const tab = () => {
  const kept = new Map<string, string>();
  const it = { release: '/islands/deck-1.js', isFree: true, isOnline: true, reloads: 0 };
  const open = (storage?: () => never) =>
    createRenew({
      page: { querySelector: () => ({ getAttribute: () => it.release }) } as never,
      online: () => it.isOnline,
      isFree: () => it.isFree,
      kept:
        storage ??
        (() => ({
          getItem: (key) => kept.get(key) ?? null,
          setItem: (key, value) => void kept.set(key, value),
        })),
      reload: () => {
        it.reloads += 1;
      },
    });
  return { it, open };
};

test('the page loads itself anew once for a release, whatever is missing in it after that', () => {
  const { it, open } = tab();
  const renew = open();
  // Two parts of one page that do not come are one reason.
  expect([renew(), renew(), it.reloads]).toEqual([true, true, 1]);
  const next = open();
  expect([next(), next(), it.reloads]).toEqual([false, false, 1]);
  it.release = '/islands/deck-2.js';
  expect([open()(), it.reloads]).toEqual([true, 2]);
});

test('not offline, not over something open, and not where it could not know of the first time', () => {
  const { it, open } = tab();
  const renew = open();
  it.isOnline = false;
  expect(renew()).toBe(false);
  it.isOnline = true;
  it.isFree = false;
  expect(renew()).toBe(false);
  it.isFree = true;
  const blocked = open(() => {
    throw new DOMException('no', 'SecurityError');
  });
  expect([blocked(), it.reloads]).toEqual([false, 0]);
  expect([renew(), it.reloads]).toEqual([true, 1]);
});
