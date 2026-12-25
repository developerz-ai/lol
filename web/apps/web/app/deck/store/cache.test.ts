import { expect, test } from 'bun:test';
import { aBox, aSession, FakeHost } from '../../../test/relay';
import { forgetKept, isOthers, type Kept, readKept, writeKept } from './cache';

const KEPT: Kept = {
  me: { uid: 'gh:1', login: 'ada', name: 'Ada', avatar: null },
  relays: [
    {
      id: 'r',
      name: 'home',
      address: 'https://home.example.com',
      seenAt: 5,
      info: null,
      boxes: [aBox('b1')],
      sessions: [aSession('s1', 'b1')],
    },
  ],
};
const DRAFT = 'lol.draft.r/s1';

/** A browser with this copy and a draft in it. */
const having = (copy: string | undefined, here: string | undefined = 'gh:1'): FakeHost => {
  const host = new FakeHost();
  host.here = here;
  if (copy !== undefined) host.write('lol.deck', copy);
  host.write(DRAFT, 'half a thought');
  return host;
};
const text = (kept: object): string => JSON.stringify({ v: 1, ...kept });

test('what was kept comes back, until it is taken away', () => {
  const host = having(undefined);
  expect(readKept(host)).toBeUndefined();
  expect(host.read(DRAFT)).toBe('half a thought');
  writeKept(host, KEPT);
  expect(readKept(host)).toEqual(KEPT);
  forgetKept(host);
  expect([...host.kept]).toEqual([]);
});

test('a row that does not fit is not there; those around it are', () => {
  const [relay] = KEPT.relays;
  const bad = { ...aSession('s2', 'b1'), goal: 5 };
  const relays = [
    { ...relay, info: { id: 5 }, sessions: [bad, aSession('s1', 'b1')] },
    { ...relay, boxes: 'none' },
    null,
  ];
  expect(readKept(having(text({ ...KEPT, relays })))).toEqual(KEPT);
});

test('of an older page’s copy only the owner is read', () => {
  const host = having(JSON.stringify({ ...KEPT, v: 0 }));
  expect(readKept(host)).toEqual({ me: KEPT.me, relays: [] });
  expect(host.read(DRAFT)).toBe('half a thought');
});

test('of somebody else nothing is left, nor when nobody can say whose it was', () => {
  for (const host of [
    having(text(KEPT), 'gh:2'),
    having('{"v":1,"me":'),
    having(text({ relays: [] })),
  ]) {
    expect(isOthers(host)).toBe(true);
    expect(readKept(host)).toBeUndefined();
    expect([...host.kept]).toEqual([]);
    expect(isOthers(host)).toBe(false);
  }
});

test('while nobody knows who is here, it stays and is not called somebody else’s', () => {
  const host = having(text(KEPT));
  host.here = undefined;
  expect(isOthers(host)).toBe(false);
  expect(readKept(host)).toEqual(KEPT);
  expect(host.read(DRAFT)).toBe('half a thought');
});
