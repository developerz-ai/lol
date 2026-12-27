import { expect, test } from 'bun:test';
import type { SessionState } from '@web/protocol';
import { goalOf, isActive, isRunning, needsYou, takesPlace, terminalName } from './state';

const STATES: readonly SessionState[] = [
  'queued',
  'starting',
  'idle',
  'working',
  'asking',
  'paused',
  'parked',
  'done',
  'blocked',
  'stopped',
  'ended',
];
const those = (is: (state: SessionState) => boolean): readonly SessionState[] => STATES.filter(is);

test('yellow is for a question, a run only a person can move, and one nobody looked at', () => {
  expect(those((state) => needsYou({ state, unseen: false }))).toEqual(['asking', 'blocked']);
  expect(needsYou({ state: 'done', unseen: true })).toBe(true);
});

test('what runs goes on by itself', () => {
  expect(those((state) => isRunning({ state }))).toEqual([
    'starting',
    'working',
    'asking',
    'parked',
  ]);
});

test('a terminal is alive while a program runs in it, a task while its work goes on', () => {
  const shell = { kind: 'shell', state: 'idle' } as const;
  expect(isActive({ ...shell, runs: 'claude' })).toBe(true);
  // At its prompt, and where nobody can tell.
  expect(isActive({ ...shell, runs: null })).toBe(false);
  expect(isActive(shell)).toBe(false);
  expect(isActive({ kind: 'lol', state: 'working' })).toBe(true);
  expect(isActive({ kind: 'lol', state: 'done' })).toBe(false);
});

test('a place is taken by a lol whose process is there; not by a terminal or somebody else’s', () => {
  const lol = { kind: 'lol', external: false } as const;
  expect(those((state) => !takesPlace({ ...lol, state }))).toEqual(['queued', 'done', 'ended']);
  expect(takesPlace({ kind: 'shell', external: false, state: 'idle' })).toBe(false);
  expect(takesPlace({ kind: 'lol', external: true, state: 'working' })).toBe(false);
});

test('a goal is what was asked, without the command, on one line', () => {
  expect(goalOf({ goal: null })).toBeNull();
  expect(goalOf({ goal: '/goal   ' })).toBeNull();
  expect(goalOf({ goal: '/feature sell\n  more' })).toBe('sell more');
  expect(goalOf({ goal: '/init the docs' })).toBe('/init the docs');
});

test('a terminal is called by what runs in it, else by where it is', () => {
  expect(terminalName({ name: 'acme/api' })).toBe('acme/api');
  expect(terminalName({ name: 'acme/api', runs: null })).toBe('acme/api');
  expect(terminalName({ name: 'acme/api', runs: 'htop' })).toBe('htop');
});
