import { expect, test } from 'bun:test';
import type { Box, Session } from '@web/protocol';
import { placeOfShell, shellHere } from './new-terminal';
import type { Place } from './place';

const session = (id: string, more: Partial<Session> = {}): Session =>
  ({ id, box: 'r/a', kind: 'lol', beside: null, dir: '/srv/shop', ...more }) as Session;

/** A task on `a`, a shell beside it that went elsewhere, a shell of `b` alone. */
const SESSIONS = [
  session('r/1'),
  session('r/2', { kind: 'shell', beside: 'r/1', dir: '/srv/shop/api' }),
  session('r/3', { kind: 'shell', box: 'r/b', dir: '/etc' }),
];

const deck = (
  states: Readonly<Record<string, Box['state']>> = { 'r/a': 'online', 'r/b': 'online' },
) => ({
  session: (id: string) => SESSIONS.find((each) => each.id === id),
  box: (id: string) => ({ state: states[id] }) as Box,
  boxIds: () => Object.keys(states),
});

const at = (place: Place, box?: string) => shellHere(deck(), place, box);
const HOME = { dir: '~', kind: 'shell' } as const;

test('with several servers and none in view it asks which', () => {
  expect(at({ at: 'fleet' })).toBeUndefined();
  expect(at({ at: 'session', session: 'r/gone' })).toBeUndefined();
  expect(shellHere(deck({}), { at: 'fleet' })).toBeUndefined();
  // Only one of them answers: that one.
  const one = deck({ 'r/a': 'offline', 'r/b': 'online' });
  expect(shellHere(one, { at: 'fleet' })).toEqual({ box: 'r/b', ...HOME });
});

test('on a task’s page it opens beside the task, in its folder', () => {
  const beside = { box: 'r/a', kind: 'shell', beside: 'r/1' } as const;
  expect(at({ at: 'session', session: 'r/1' })).toEqual({ ...beside, dir: '/srv/shop' });
  expect(at({ at: 'session', session: 'r/1', tab: 'term' })).toEqual({
    ...beside,
    dir: '/srv/shop',
  });
  // A shell is in front: where that one is by now.
  expect(at({ at: 'session', session: 'r/1', tab: 'r/2' })).toEqual({
    ...beside,
    dir: '/srv/shop/api',
    like: 'r/2',
  });
});

test('a server’s own terminal opens like the one in view, on another server at home', () => {
  const place: Place = { at: 'session', session: 'r/3' };
  expect(at(place)).toEqual({ box: 'r/b', dir: '/etc', kind: 'shell', like: 'r/3' });
  expect(at(place, 'r/a')).toEqual({ box: 'r/a', ...HOME });
  expect(at({ at: 'box', box: 'r/a' })).toEqual({ box: 'r/a', ...HOME });
});

test('a shell beside a task is on the page of the task', () => {
  const [, beside, own] = SESSIONS as [Session, Session, Session];
  expect(placeOfShell(beside)).toEqual({ at: 'session', session: 'r/1', tab: 'r/2' });
  expect(placeOfShell(own)).toEqual({ at: 'session', session: 'r/3' });
});
