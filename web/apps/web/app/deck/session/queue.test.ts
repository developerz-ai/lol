import { expect, test } from 'bun:test';
import { session } from '../stage/scene';
import { placeOf } from './queue';

const NOW = 1_000_000;
const one = (id: string, state: Parameters<typeof session>[4], startedAt: number) =>
  session('r', id, 'box-1', NOW, { ...state, startedAt });

test('those that work, and those that wait longer', () => {
  const me = one('me', { state: 'queued' }, 30);
  const all = [
    one('late', { state: 'queued' }, 40),
    me,
    one('early', { state: 'queued' }, 20),
    one('b', { state: 'asking' }, 9),
    one('a', { state: 'working' }, 5),
    one('done', { state: 'done' }, 1),
    one('shell', { state: 'idle', kind: 'shell' }, 1),
  ];
  const place = placeOf(me, all);
  expect(place.before).toBe(1);
  expect(place.working.map((each) => each.id)).toEqual(['r/a', 'r/b']);
});

test('one that is not on the list any more has nobody before it', () => {
  expect(placeOf(one('me', { state: 'queued' }, 1), [])).toEqual({ working: [], before: 0 });
});
