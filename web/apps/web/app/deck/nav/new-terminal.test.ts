import { afterEach, describe, expect, test } from 'bun:test';
import type { Box, Session } from '@web/protocol';
import { createOpener, placeOfShell, shellHere } from './new-terminal';
import { linkOf, type Place } from './place';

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

describe('opening one', () => {
  const world = () => {
    let place: Place = { at: 'box', box: 'home/b1' };
    let sheet: unknown;
    const did: unknown[] = [];
    const answers: { ok: (shell: unknown) => void; no: (error: Error) => void }[] = [];
    const opener = createOpener(
      {
        session: () => undefined,
        box: () => ({ state: 'online' }),
        boxIds: () => ['home/b1', 'home/b2'],
        call: (at: string, name: string) =>
          new Promise((ok, no) => {
            did.push([name, at]);
            answers.push({ ok, no });
          }),
      } as never,
      {
        place: () => place,
        sheet: () => sheet,
        close: () => undefined,
        open: (next: { name: string }) => did.push(['sheet', next.name]),
        go: (to: Place) => did.push(['go', linkOf(to)]),
      } as never,
      { fail: (error) => did.push(['fail', (error as Error).message]) },
    );
    put('document', { activeElement: { focus: () => did.push(['focus']) } });
    return {
      opener,
      did,
      answers,
      goes: (to: Place) => {
        place = to;
      },
      writes: () => {
        sheet = { name: 'start' };
      },
    };
  };
  const undo: (() => void)[] = [];
  afterEach(() => {
    for (const each of undo.splice(0)) each();
  });
  const put = (name: string, value: unknown): void => {
    const was = Object.getOwnPropertyDescriptor(globalThis, name);
    undo.push(() => {
      if (was === undefined) Reflect.deleteProperty(globalThis, name);
      else Object.defineProperty(globalThis, name, was);
    });
    Object.defineProperty(globalThis, name, { value, configurable: true });
  };
  const shell = { id: 'home/s9', beside: null };

  test('goes to it once it is there, and a second press meanwhile opens no other', async () => {
    const { opener, did, answers } = world();
    opener.open();
    await Bun.sleep(0);
    expect(opener.opening()).toBe('home/b1');
    opener.open();
    expect(answers).toHaveLength(1);
    answers[0]?.ok(shell);
    await Bun.sleep(0);
    expect(did).toEqual([
      ['session.start', 'home/b1'],
      ['go', '#/session/home/s9'],
    ]);
    expect(opener.opening()).toBeUndefined();
  });

  test('whoever went on, or writes in a sheet, is not called back', async () => {
    for (const leave of ['goes', 'writes'] as const) {
      const it = world();
      it.opener.open();
      if (leave === 'goes') it.goes({ at: 'settings' });
      else it.writes();
      it.answers[0]?.ok(shell);
      await Bun.sleep(0);
      expect(it.did).toEqual([['session.start', 'home/b1']]);
    }
  });

  test('a refusal is said, and the focus is where it was', async () => {
    const { opener, did, answers } = world();
    opener.open('home/b2');
    answers[0]?.no(new RangeError('full'));
    await Bun.sleep(0);
    expect(did).toEqual([['session.start', 'home/b2'], ['fail', 'full'], ['focus']]);
  });

  test('with several servers and none in view it asks which', () => {
    const { opener, did, goes } = world();
    goes({ at: 'fleet' });
    opener.open();
    expect(did).toEqual([['sheet', 'switch']]);
  });

  test('a letter is the terminal’s in front, for as long as there is one', () => {
    const { opener } = world();
    expect(opener.take()).toBe(false);
    const first = opener.serve(() => true);
    expect(opener.take()).toBe(true);
    const second = opener.serve(() => true);
    first(); // the one before leaves later than the next one comes
    expect(opener.take()).toBe(true);
    second();
    expect(opener.take()).toBe(false);
  });
});
