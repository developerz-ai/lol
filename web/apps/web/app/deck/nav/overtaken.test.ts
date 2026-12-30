import { afterEach, describe, expect, mock, test } from 'bun:test';
import { navOver } from '../../../test/history';
import { linkOf } from './place';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createNav } = await import('./nav');

const { open, stops, stopAll } = navOver(createNav, flush);
afterEach(stopAll);

describe('two things at once, and a browser that takes a step only later', () => {
  type Page = ReturnType<typeof open>;
  const [FLEET, ONE, TWO, OTHER] = ['#/', '#/box/home/b1', '#/box/home/b2', '#/settings'];
  const FIRST = {
    /** By its x, by Escape, by a press beside it: all of them end here. */
    'a sheet is closed': ({ nav }: Page) => {
      nav.open({ name: 'keys' });
      nav.close();
    },
    'the arrow back': ({ nav }: Page) => {
      nav.go({ at: 'box', box: 'home/b2' });
      nav.back();
    },
  };
  const THEN = {
    'nothing else': () => undefined,
    'it is closed once more': ({ nav }: Page) => nav.close(),
    'a shortcut opens a sheet': ({ nav }: Page) => nav.open({ name: 'start' }),
    /** Or a link: all of them come here (`follow.ts`). */
    'a shortcut leads somewhere': ({ nav }: Page) => nav.go({ at: 'settings' }),
    'an address is typed': ({ type }: Page) => type('#/settings'),
    'the page goes on by itself': ({ nav }: Page) =>
      nav.go({ at: 'box', box: 'home/b2' }, { replace: true }),
    'the arrow back': ({ nav }: Page) => nav.back(),
    'the browser’s Back': ({ host }: Page) => host.history.back(),
    'the browser’s Forward': ({ forward }: Page) => forward(),
    'the page is loaded again': ({ nav, host }: Page) => {
      nav.stop();
      const again = createNav(host);
      stops.push(() => again.stop());
      return again;
    },
  };
  /** Where one is in the end, and what each Back shows from there until it leads out of the deck. */
  const ENDS: Record<keyof typeof FIRST, Record<keyof typeof THEN, readonly string[]>> = {
    'a sheet is closed': {
      'nothing else': [ONE, FLEET],
      'it is closed once more': [ONE, FLEET],
      'a shortcut opens a sheet': [`${ONE} start`, ONE, FLEET],
      'a shortcut leads somewhere': [OTHER, ONE, FLEET],
      'an address is typed': [OTHER, ONE, FLEET],
      'the page goes on by itself': [TWO, FLEET],
      'the arrow back': [FLEET],
      'the browser’s Back': [FLEET],
      'the browser’s Forward': [ONE, FLEET],
      'the page is loaded again': [ONE, FLEET],
    },
    'the arrow back': {
      'nothing else': [ONE, FLEET],
      'it is closed once more': [ONE, FLEET],
      'a shortcut opens a sheet': [`${ONE} start`, ONE, FLEET],
      'a shortcut leads somewhere': [OTHER, ONE, FLEET],
      // The browser's own, both of them: the step was asked for first, and it wins.
      'an address is typed': [ONE, FLEET],
      'the page goes on by itself': [ONE, FLEET],
      'the arrow back': [FLEET],
      'the browser’s Back': [FLEET],
      'the browser’s Forward': [TWO, ONE, FLEET],
      'the page is loaded again': [ONE, FLEET],
    },
  };
  const keysOf = <K extends string>(all: Record<K, unknown>): readonly K[] =>
    Object.keys(all) as K[];

  for (const late of ['from there', 'from here'] as const) {
    for (const first of keysOf(FIRST)) {
      for (const then of keysOf(THEN)) {
        // Counted from that address, a step back ends on the page that was to be left.
        const isLost = late === 'from here' && first === 'the arrow back';
        const ends =
          isLost && then === 'an address is typed' ? [TWO, ONE, FLEET] : ENDS[first][then];
        test(`${first}, ${then}; counted ${late}`, () => {
          const page = open(FLEET, late);
          page.nav.go({ at: 'box', box: 'home/b1' });
          FIRST[first](page);
          const nav = THEN[then](page) ?? page.nav;
          const seen: string[] = [];
          for (page.land(); !page.isOut() && seen.length < 9; page.land()) {
            flush();
            seen.push([linkOf(nav.place()), nav.sheet()?.name ?? []].flat().join(' '));
            expect(page.host.location.hash).toBe(linkOf(nav.place()));
            page.host.history.back();
          }
          expect(seen).toEqual([...ends]);
        });
      }
    }
  }

  test('the clock of a step that has landed does not end the wait for the next', () => {
    const { nav, seen, land, later } = open(FLEET, 'from there');
    for (const box of ['home/b1', 'home/b2', 'home/b3']) nav.go({ at: 'box', box });
    nav.back();
    land();
    nav.back();
    nav.go({ at: 'settings' });
    later(1); // the first one's
    expect(seen()).toEqual([TWO, undefined]);
    land();
    expect(seen()).toEqual([OTHER, undefined]);
    nav.back();
    land();
    expect(seen()).toEqual([ONE, undefined]);
  });

  test('the sections of the settings are one page, also for who is quicker than a step', () => {
    const { nav, seen, land } = open(FLEET, 'from there');
    nav.go({ at: 'settings' });
    nav.go({ at: 'settings', section: 'key' });
    nav.go({ at: 'settings', section: 'look' });
    nav.back();
    nav.go({ at: 'settings', section: 'account' });
    land();
    expect(seen()).toEqual(['#/settings/account', undefined]);
    for (const before of ['#/settings', FLEET]) {
      nav.back();
      land();
      expect(seen()).toEqual([before, undefined]);
    }
  });

  for (const isOpen of [false, true]) {
    test(`they are one page over a sheet that ${isOpen ? 'is open' : 'was closed'} as well`, () => {
      const { nav, seen, land } = open(FLEET, 'from there');
      nav.go({ at: 'settings' });
      nav.go({ at: 'settings', section: 'key' });
      nav.open({ name: 'keys' });
      if (!isOpen) nav.close();
      nav.go({ at: 'settings', section: 'look' });
      expect(seen()).toEqual(['#/settings/look', undefined]);
      nav.go({ at: 'box', box: 'home/b1' });
      for (const before of ['#/settings/look', '#/settings', FLEET]) {
        nav.back();
        land();
        expect(seen()).toEqual([before, undefined]);
      }
    });

    test(`and Back leaves them at once, with a sheet that ${isOpen ? 'is open' : 'was closed'}`, () => {
      const { nav, seen, land } = open(FLEET, 'from there');
      nav.go({ at: 'settings' });
      nav.go({ at: 'settings', section: 'key' });
      nav.open({ name: 'keys' });
      if (!isOpen) nav.close();
      nav.go({ at: 'settings', section: 'look' });
      nav.back();
      land();
      expect(seen()).toEqual(['#/settings', undefined]);
    });
  }

  test('closed is closed at once, and the next one is not drawn anew', () => {
    const { nav, seen, land } = open(ONE, 'from there');
    nav.open({ name: 'keys' });
    nav.close();
    expect(seen()).toEqual([ONE, undefined]);
    nav.open({ name: 'start', text: 'typed' });
    expect(seen()).toEqual([ONE, 'start']);
    const drawn = nav.sheet();
    land();
    seen();
    expect(nav.sheet()).toBe(drawn);
  });
});
