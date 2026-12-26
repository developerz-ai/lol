import { afterEach, spyOn } from 'bun:test';
import { expect, test } from '@ultimat3/testing';
import { loadOver, once, setOver, whenIdle } from './later';

const over = {} as Awaited<ReturnType<typeof loadOver>>;

afterEach(() => {
  setOver(async () => over);
});

test('a load that failed is tried again by the next who asks, one that works is not', async () => {
  let asked = 0;
  const load = once(async () => {
    asked += 1;
    if (asked === 1) throw new TypeError('Failed to fetch');
    return 'here';
  });
  const both = await Promise.allSettled([load(), load()]);
  expect(both.map((each) => each.status)).toEqual(['rejected', 'rejected']);
  expect(asked).toBe(1);
  expect(await load()).toBe('here');
  expect(await load()).toBe('here');
  expect(asked).toBe(2);
});

test('the menus and dialogs come from where the deck says', async () => {
  setOver(async () => over);
  expect(await loadOver()).toBe(over);
});

test('without an idle time to ask for, as in Safari, it is soon, and can be called off', () => {
  const later = spyOn(globalThis, 'setTimeout');
  const off = spyOn(globalThis, 'clearTimeout');
  const run = (): void => undefined;
  whenIdle(run)();
  const made = later.mock.results.at(-1)?.value;
  expect(later).toHaveBeenCalledWith(run, 200);
  expect(off).toHaveBeenCalledWith(made);
  later.mockRestore();
  off.mockRestore();
});

test('with an idle time to ask for it runs in that, and can be called off', () => {
  const did: unknown[] = [];
  const own = ['requestIdleCallback', 'cancelIdleCallback'].map(
    (name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const,
  );
  Object.assign(globalThis, {
    requestIdleCallback: (run: () => void, { timeout }: { timeout: number }) => {
      did.push(timeout);
      run();
      return 7;
    },
    cancelIdleCallback: (id: number) => did.push(['off', id]),
  });
  try {
    whenIdle(() => did.push('ran'))();
    expect(did).toEqual([5000, 'ran', ['off', 7]]);
  } finally {
    for (const [name, was] of own) {
      if (was === undefined) Reflect.deleteProperty(globalThis, name);
      else Object.defineProperty(globalThis, name, was);
    }
  }
});
