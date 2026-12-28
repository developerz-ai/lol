import { expect, test } from 'bun:test';
import { type LinkEvent, type LinkState, percentOf } from './link';

test('nobody can say how far a run without an ETA and without a list is', () => {
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: null, progress: [0, 0] })).toBeNull();
  expect(percentOf({ state: 'idle', elapsed_s: 90, eta_s: 10, progress: [1, 2] })).toBeNull();
});

test('the ETA goes before the list, and 100 is only what is done', () => {
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: 10, progress: [1, 4] })).toBe(90);
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: null, progress: [1, 4] })).toBe(25);
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: 0, progress: [4, 4] })).toBe(99);
  expect(percentOf({ state: 'working', elapsed_s: 1, eta_s: 9000, progress: [0, 4] })).toBe(1);
  expect(percentOf({ state: 'done', elapsed_s: 90, eta_s: null, progress: [3, 4] })).toBe(100);
});

test('a question of `lol -p` has the command that goes on with the answers, one of a REPL has none', () => {
  const asked = { questions: [{ q: 'Which?', options: ['a', 'b'] }], until: null };
  const go = "lol -p --resume=id:83 -- '<answers>'";
  const states: readonly LinkState['ask'][] = [asked, { ...asked, continue: go }];
  const events: readonly Extract<LinkEvent, { readonly t: 'ask' }>[] = [
    { at: 0, t: 'ask', ...asked },
    { at: 0, t: 'ask', ...asked, continue: go },
  ];
  expect(states.map((ask) => ask?.continue)).toEqual([undefined, go]);
  expect(events.map((ask) => ask.continue)).toEqual([undefined, go]);
});
