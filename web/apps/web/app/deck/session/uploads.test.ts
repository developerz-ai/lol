import { beforeEach, expect, mock, test } from 'bun:test';
import type { Uploads } from './uploads';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { uploadsOf } = await import('./uploads');

const tasks = new Set<string>();
const told: string[] = [];
let ends: { readonly done: (path: string) => void; readonly fail: (why: Error) => void }[] = [];
const deck = {
  session: (id: string) => (tasks.has(id) ? { id } : undefined),
  upload: () => new Promise<string>((done, fail) => void ends.push({ done, fail })),
} as unknown as Parameters<typeof uploadsOf>[0];
const of = (id: string): Uploads => uploadsOf(deck, id, (error) => void told.push(String(error)));
const file = () => new File(['xy'], 'a.bin');
const settle = () => new Promise((done) => setImmediate(done));
/** Opens the page of a task; what is returned leaves it. */
const look = (id: string): (() => void) => {
  tasks.add(id);
  return of(id).into(() => undefined);
};

beforeEach(() => {
  tasks.clear();
  told.length = 0;
  ends = [];
});

test('a task that is only looked at leaves nothing behind', async () => {
  const leave = look('home/1');
  const seen = of('home/1');
  // Another page of it comes before the first one goes.
  const leaveToo = seen.into(() => undefined);
  leave();
  expect(of('home/1')).toBe(seen);
  leaveToo();
  expect(of('home/1')).not.toBe(seen);
});

test('one that has something on its way is kept until that is there', async () => {
  const leave = look('home/2');
  const seen = of('home/2');
  seen.add([file()]);
  leave();
  expect(of('home/2')).toBe(seen);
  ends[0]?.done('up/a.bin');
  await settle();
  expect(of('home/2')).not.toBe(seen);
});

test('one that failed is kept until somebody has put it away, or closed the task', async () => {
  for (const isClosed of [false, true]) {
    const leave = look('home/3');
    const seen = of('home/3');
    seen.add([file()]);
    leave();
    if (isClosed) tasks.clear();
    ends.at(-1)?.fail(new TypeError('The disk is full.'));
    await settle();
    expect(told).toHaveLength(1);
    expect(of('home/3') === seen).toBe(!isClosed);
    if (isClosed) continue;
    const leaveAgain = look('home/3');
    const [one] = seen.all();
    seen.drop(one?.id ?? 0);
    leaveAgain();
    expect(of('home/3')).not.toBe(seen);
  }
});

test('a task that is closed on its own page takes what failed there with it', async () => {
  const leave = look('home/4');
  const seen = of('home/4');
  seen.add([file()]);
  ends[0]?.fail(new TypeError('The disk is full.'));
  await settle();
  tasks.clear();
  leave();
  expect(of('home/4')).not.toBe(seen);
});

test('one that is given up is off the list at once, and says nothing more', async () => {
  const leave = look('home/7');
  const seen = of('home/7');
  seen.add([file(), file()]);
  await settle();
  seen.drop(seen.all()[0]?.id ?? 0);
  leave();
  ends[0]?.fail(new TypeError('It was given up.'));
  await settle();
  expect([seen.all().length, told]).toEqual([1, []]);
  expect(of('home/7')).toBe(seen);
  ends[1]?.done('up/a.bin');
  await settle();
  expect(of('home/7')).not.toBe(seen);
});

test('one that was closed from elsewhere goes with the next page that is left', async () => {
  const leave = look('home/5');
  const seen = of('home/5');
  seen.add([file()]);
  leave();
  ends[0]?.fail(new TypeError('The disk is full.'));
  await settle();
  const leaveAnother = look('home/6');
  leaveAnother();
  expect(of('home/5')).toBe(seen);
  tasks.delete('home/5');
  look('home/6')();
  expect(of('home/5')).not.toBe(seen);
});
