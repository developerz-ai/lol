import { afterEach, describe, expect, mock, test } from 'bun:test';
import { aWindow, navOver } from '../../../test/history';
import type { Place } from './place';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createNav } = await import('./nav');
const { startHere } = await import('./start-here');

const { open, stops, stopAll } = navOver(createNav, flush);
afterEach(stopAll);

test('what a sheet was opened for is not asked for again by a reload, and nothing is drawn anew', () => {
  const { host, nav, seen } = open();
  const files = { name: 'files', box: 'home/b1', of: 'home/s1', dir: '/w' } as const;
  nav.open({ ...files, at: { path: '/w/a.ts', kind: 'file', root: '/w' } });
  seen();
  const shown = nav.sheet();
  nav.settle(files);
  seen();
  expect(nav.sheet()).toBe(shown);
  const again = createNav(host);
  stops.push(() => again.stop());
  expect(again.sheet()).toEqual(files);
  // Closed by then: it does not come back.
  nav.close();
  nav.settle(files);
  expect(seen()).toEqual(['', undefined]);
});

test('what took a while to find out takes no place from what was opened since', () => {
  const { nav, seen } = open();
  nav.open({ name: 'keys' });
  // Told before anything is drawn, as while the script of that sheet is on its way.
  nav.open({ name: 'switch' }, { late: true });
  expect(seen()).toEqual(['', 'keys']);
  nav.close();
  nav.open({ name: 'switch' }, { late: true });
  expect(seen()).toEqual(['', 'switch']);
});

describe('back', () => {
  test('of a link opened from outside is the fleet, not the page before the deck', () => {
    const { nav, seen, entries } = open('#/box/home/b1');
    nav.back();
    expect(seen()).toEqual(['#/', undefined]);
    expect(entries()).toBe(1);
  });

  test('goes where one came from', () => {
    const { nav, seen } = open();
    nav.go({ at: 'box', box: 'home/b1' });
    nav.go({ at: 'session', session: 'home/s1' });
    nav.back();
    expect(seen()).toEqual(['#/box/home/b1', undefined]);
    expect(nav.place()).toEqual({ at: 'box', box: 'home/b1' });
  });

  test('goes where one came from by an address that was typed too', () => {
    const { nav, seen, type } = open('#/box/home/b1');
    type('#/session/home/s1');
    type('#/session/home/s2');
    expect(seen()).toEqual(['#/session/home/s2', undefined]);
    nav.back();
    expect(seen()).toEqual(['#/session/home/s1', undefined]);
    nav.back();
    nav.back();
    // Before the first of them lies what was there before the deck.
    expect(seen()).toEqual(['#/', undefined]);
  });

  test('passes by what is over, and once only', () => {
    const { nav, seen, type } = open('#/session/home/s0');
    const over = (place: Place): boolean => place.at === 'session' && place.session !== 'home/ok';
    for (const id of ['ok', 's1', 's2']) type(`#/session/home/${id}`);
    nav.back(over);
    expect(seen()).toEqual(['#/session/home/ok', undefined]);
    nav.back();
    expect(seen()).toEqual(['#/session/home/s0', undefined]);
    nav.back(over);
    expect(seen()).toEqual(['#/', undefined]);
  });

  test('closes a sheet and stays on the page', () => {
    const { nav, seen, host } = open('#/box/home/b1');
    nav.open({ name: 'start' });
    expect(seen()).toEqual(['#/box/home/b1', 'start']);
    host.history.back();
    expect(seen()).toEqual(['#/box/home/b1', undefined]);
  });
});

describe('sheets', () => {
  test('one takes the place of another, and closing both is one step', () => {
    const { nav, seen, entries } = open();
    nav.close();
    nav.open({ name: 'switch' });
    nav.open({ name: 'keys' });
    expect(seen()).toEqual(['', 'keys']);
    expect(entries()).toBe(2);
    nav.close();
    expect(seen()).toEqual(['', undefined]);
  });

  test('going somewhere from a sheet takes its place in the history', () => {
    const { nav, seen, entries } = open();
    nav.open({ name: 'switch' });
    nav.go({ at: 'setup' });
    expect(entries()).toBe(2);
    nav.back();
    expect(seen()).toEqual(['', undefined]);
  });

  test('one that was open at a reload still closes', () => {
    const { nav, host, seen } = open('#/');
    host.history.replaceState({ deck: { depth: 0, sheet: { name: 'keys' } } }, '');
    nav.close();
    expect(seen()).toEqual(['#/', undefined]);
  });
});

test('the page moves on under a sheet: that stays, with what is typed in it', () => {
  const { nav, seen, entries } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  seen();
  const sheet = nav.sheet();
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  expect(seen()).toEqual(['#/session/r/s2', 'start']);
  // The same one: another object would be drawn anew, and empty.
  expect(nav.sheet()).toBe(sheet as never);
  expect(entries()).toBe(2);
  // Under the sheet is where it went, not where it was: what is there may be over.
  nav.close();
  expect(seen()).toEqual(['#/session/r/s2', undefined]);
  nav.back();
  expect(seen()).toEqual(['#/', undefined]);
});

test('the step before a sheet is told once where the page went on: later it knows better', () => {
  const { nav, seen, forward, host } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  nav.go({ at: 'session', session: 'r/s3' }, { replace: true });
  host.history.back();
  expect(seen()).toEqual(['#/session/r/s3', undefined]);
  nav.go({ at: 'session', session: 'r/s4' }, { replace: true });
  forward();
  expect(seen()).toEqual(['#/session/r/s3', 'start']);
  host.history.back();
  expect(seen()).toEqual(['#/session/r/s4', undefined]);
});

test('open again by Forward, a sheet is over a page that can go on once more', () => {
  const { nav, seen, forward, host } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  host.history.back();
  forward();
  nav.go({ at: 'session', session: 'r/s3' }, { replace: true });
  host.history.back();
  expect(seen()).toEqual(['#/session/r/s3', undefined]);
  // Also when the page went on by itself in between.
  nav.go({ at: 'session', session: 'r/s4' }, { replace: true });
  forward();
  nav.go({ at: 'session', session: 'r/s5' }, { replace: true });
  host.history.back();
  expect(seen()).toEqual(['#/session/r/s5', undefined]);
});

test('the page that moved on under a sheet is the one before what comes of the sheet', () => {
  const page = open('#/');
  page.nav.go({ at: 'session', session: 'r/s1' });
  page.nav.open({ name: 'start', box: 'r/b' });
  page.nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  // Also after a reload.
  page.nav.stop();
  const nav = createNav(page.host);
  stops.push(() => nav.stop());
  nav.open({ name: 'switch' });
  nav.go({ at: 'session', session: 'r/new' });
  nav.back();
  flush();
  expect(page.host.location.hash).toBe('#/session/r/s2');
  expect(nav.place()).toEqual({ at: 'session', session: 'r/s2' });
  nav.back();
  flush();
  expect(page.host.location.hash).toBe('#/');
});

test('what comes of a sheet takes its step, and no step back is asked for', () => {
  const { nav, seen, entries, host } = open('#/', 'from there');
  nav.close();
  nav.open({ name: 'switch', pick: 'terminal' });
  nav.close();
  expect(seen()).toEqual(['#/', undefined]);
  nav.go({ at: 'session', session: 'r/s' });
  expect(seen()).toEqual(['#/session/r/s', undefined]);
  expect(entries()).toBe(2);
  expect(host.history.state).toMatchObject({ deck: { depth: 1, spare: false } });
});

test('where one is already, chosen in a sheet, is no step: Back leads on from there', () => {
  const { nav, seen, host } = open('#/');
  nav.go({ at: 'settings' });
  nav.open({ name: 'switch' });
  nav.go({ at: 'settings' });
  expect(seen()).toEqual(['#/settings', undefined]);
  host.history.back();
  expect(seen()).toEqual(['#/', undefined]);
});

test('after a sheet was closed the browser’s Back leads out of the deck from its first page, as ever', () => {
  const { nav, seen, host, land, isOut } = open('#/box/home/b1', 'from there');
  nav.open({ name: 'keys' });
  nav.close();
  host.history.back();
  land();
  expect([...seen(), isOut()]).toEqual(['#/box/home/b1', undefined, true]);
});

test('the address of where one is changes nothing, also where the browser forgets what it knew', () => {
  const { nav, seen, host, type } = open('#/');
  nav.go({ at: 'box', box: 'home/b1' });
  nav.go({ at: 'settings' });
  nav.open({ name: 'keys' });
  nav.close();
  host.history.replaceState(null, '');
  type('#/settings');
  host.history.back();
  expect(seen()).toEqual(['#/box/home/b1', undefined]);
});

describe('the arrow back', () => {
  test('pressed twice at the second place leads to the fleet, and not out of the deck', () => {
    const { nav, seen, land, isOut } = open('#/box/home/b1', 'from there');
    nav.go({ at: 'settings' });
    nav.back();
    nav.back();
    land();
    expect([...seen(), isOut()]).toEqual(['#/', undefined, false]);
  });

  test('past all that is over to the fleet, and what was opened meanwhile is open there', () => {
    const { nav, seen, land } = open('#/session/r/s1', 'from there');
    nav.go({ at: 'session', session: 'r/s2' });
    nav.back((place) => place.at === 'session');
    nav.open({ name: 'keys' });
    land();
    expect(seen()).toEqual(['#/', 'keys']);
  });

  test('to a step that the browser has forgotten holds nothing up for long', () => {
    const page = aWindow('#/settings', 'from there');
    // It keeps fifty, and the page has counted more.
    page.host.history.replaceState({ deck: { depth: 60 } }, '');
    const nav = createNav(page.host);
    nav.back();
    page.land();
    nav.open({ name: 'keys' });
    flush();
    expect(nav.sheet()).toBeUndefined();
    page.later();
    flush();
    expect(nav.sheet()).toEqual({ name: 'keys' });
    nav.back();
    nav.open({ name: 'switch' });
    nav.stop();
    page.later();
    flush();
    expect(nav.sheet()).toEqual({ name: 'keys' });
  });

  test('what a step that never came was to pass by is seen on the next one', () => {
    const page = aWindow('#/settings', 'from there');
    page.host.history.replaceState({ deck: { depth: 60 } }, '');
    const nav = createNav(page.host);
    nav.back((place) => place.at === 'session');
    page.land();
    page.later();
    nav.go({ at: 'session', session: 'home/1' });
    nav.go({ at: 'box', box: 'home/b1' });
    page.host.history.back();
    page.land();
    expect(page.host.location.hash).toBe('#/session/home/1');
    nav.stop();
  });

  test('what the page that is left finds out only now opens over no other', () => {
    const { nav, seen, land } = open('#/', 'from there');
    nav.go({ at: 'settings' });
    nav.back();
    nav.open({ name: 'keys' }, { late: true });
    land();
    expect(seen()).toEqual(['#/', undefined]);
  });
});

test('going where one is, or in place of it, adds no step', () => {
  const { nav, entries, heard } = open('#/');
  nav.go({ at: 'fleet' });
  nav.go({ at: 'session', session: 'r/s' });
  nav.go({ at: 'session', session: 'r/s', tab: 'term' }, { replace: true });
  expect(entries()).toBe(2);
  nav.stop();
  expect(heard.size).toBe(0);
});

test('a new task begins where one is', () => {
  const session = { box: 'r/b', dir: '/srv/shop' };
  const deck = {
    session: (id: string) => (id === 'r/s' ? session : undefined),
  } as unknown as Parameters<typeof startHere>[0];
  expect(startHere(deck, { at: 'fleet' })).toEqual({ name: 'start' });
  expect(startHere(deck, { at: 'box', box: 'r/b' })).toEqual({ name: 'start', box: 'r/b' });
  expect(startHere(deck, { at: 'session', session: 'r/gone' })).toEqual({ name: 'start' });
  expect(startHere(deck, { at: 'session', session: 'r/s' })).toEqual({
    name: 'start',
    box: 'r/b',
    dir: '/srv/shop',
  });
  // The button of a server: what is in view counts where it is on that one.
  expect(startHere(deck, { at: 'session', session: 'r/s' }, 'r/b')).toMatchObject({
    dir: '/srv/shop',
  });
  expect(startHere(deck, { at: 'session', session: 'r/s' }, 'r/b2')).toEqual({
    name: 'start',
    box: 'r/b2',
  });
});

describe('a visit', () => {
  const visited = (at: ReturnType<typeof open>) => {
    at.seen();
    return at.nav.visit();
  };

  test('is a new one each time one goes somewhere, and the same on the way back to it', () => {
    const at = open();
    const list = visited(at);
    at.nav.go({ at: 'box', box: 'r/b' });
    const box = visited(at);
    at.nav.go({ at: 'fleet' });
    const again = visited(at);
    expect(new Set([list, box, again, undefined]).size).toBe(4);
    at.nav.back();
    expect(visited(at)).toBe(box);
    at.nav.back();
    expect(visited(at)).toBe(list);
    at.forward();
    expect(visited(at)).toBe(box);
    at.type('#/settings');
    expect([list, box, again]).not.toContain(visited(at));
    // To where one is already.
    const settings = visited(at);
    at.nav.go({ at: 'settings' });
    expect(visited(at)).toBe(settings);
  });

  test('goes on under a sheet, and while that is closed', () => {
    const at = open();
    const list = visited(at);
    at.nav.open({ name: 'switch' });
    expect(visited(at)).toBe(list);
    at.nav.close();
    expect(visited(at)).toBe(list);
    at.nav.open({ name: 'start' });
    at.host.history.back();
    expect(visited(at)).toBe(list);
  });

  test('ends where the page is replaced by another, also under a sheet', () => {
    const at = open('#/session/r/s1');
    const first = visited(at);
    at.nav.go({ at: 'box', box: 'r/b' }, { replace: true });
    const second = visited(at);
    expect(second).not.toBe(first);
    at.nav.open({ name: 'start' });
    at.nav.go({ at: 'box', box: 'r/c' }, { replace: true });
    const third = visited(at);
    expect(third).not.toBe(second);
    at.host.history.back();
    expect([at.host.location.hash, visited(at)]).toEqual(['#/box/r/c', third]);
  });

  test('of the page that moved on under a sheet is its own, also once the sheet led elsewhere', () => {
    const at = open('#/session/r/s1');
    at.nav.open({ name: 'start' });
    at.nav.go({ at: 'box', box: 'r/b' }, { replace: true });
    const under = visited(at);
    at.nav.go({ at: 'session', session: 'r/s2' });
    const led = visited(at);
    expect(led).not.toBe(under);
    at.nav.back();
    expect([at.host.location.hash, visited(at)]).toEqual(['#/box/r/b', under]);
    at.forward();
    expect([at.host.location.hash, visited(at)]).toEqual(['#/session/r/s2', led]);
  });

  test('of a section of the settings that was chosen in a sheet is found again', () => {
    const at = open();
    at.nav.go({ at: 'settings', section: 'look' });
    at.nav.open({ name: 'keys' });
    at.nav.go({ at: 'settings', section: 'key' });
    const section = visited(at);
    at.host.history.back();
    expect(at.seen()).toEqual(['', undefined]);
    at.forward();
    expect([at.host.location.hash, visited(at)]).toEqual(['#/settings/key', section]);
  });

  test('has every page, also the fleet that Back leads to from a link, and one of an older deck', () => {
    const at = open('#/box/r/b');
    const box = visited(at);
    at.nav.back();
    const fleet = visited(at);
    expect(at.host.location.hash).toBe('#/');
    expect([undefined, box]).not.toContain(fleet);
    at.nav.go({ at: 'box', box: 'r/c' });
    at.nav.back();
    expect(visited(at)).toBe(fleet);

    // As the deck before this one wrote them, and it was loaded anew since.
    const { host } = at;
    host.history.replaceState({ deck: { depth: 0 } }, '', '#/');
    host.history.pushState({ deck: { depth: 1 } }, '', '#/box/r/b');
    const nav = createNav(host);
    stops.push(() => nav.stop());
    const second = nav.visit();
    nav.back();
    at.seen();
    const first = nav.visit();
    expect(new Set([first, second, undefined]).size).toBe(3);
    at.forward();
    at.seen();
    expect(nav.visit()).toBe(second);
  });
});
