import { expect, test } from 'bun:test';
import {
  closed,
  fold,
  freshPlace,
  gone,
  kept,
  MOST_TABS,
  moved,
  openIn,
  type Place,
  shown,
  unfold,
} from './moves';
import { movedPath } from './paths';

const DIR = '/w/shop';
const at = (name: string): string => `${DIR}/${name}`;
/** `a*` is kept, `<a>` is in front. */
const tabsOf = (place: Place): string =>
  place.tabs
    .map(({ path, isKept }) => {
      const name = `${path.slice(DIR.length + 1)}${isKept ? '*' : ''}`;
      return path === openIn(place) ? `<${name}>` : name;
    })
    .join(' ');
const opened = (...names: readonly string[]): Place =>
  names.reduce(
    (place, name) => shown(place, at(name.replace('*', '')), { isKept: name.endsWith('*') }),
    freshPlace(DIR),
  );

test('one look at a file makes room for the next, and one that is kept stays', () => {
  expect(tabsOf(opened('a', 'b'))).toBe('<b>');
  expect(tabsOf(opened('a*', 'b', 'c'))).toBe('a* <c>');
  // A new one stands beside the one it was opened from.
  expect(tabsOf(shown(opened('a*', 'b*', 'c*', 'a'), at('d')))).toBe('a* <d> b* c*');
  expect(tabsOf(kept(opened('a*', 'b'), at('b')))).toBe('a* <b*>');
  // Looked at again it is kept as before.
  expect(tabsOf(shown(opened('a*', 'b'), at('a')))).toBe('<a*> b');
});

test('its changes are shown until its text is asked for, and a switch to it asks for neither', () => {
  const place = shown(opened('a*'), at('b'), { isChange: true });
  const changesOf = (one: Place) => one.tabs.map(({ isChange }) => isChange);
  expect(changesOf(place)).toEqual([false, true]);
  expect(changesOf(shown(shown(place, at('a')), at('b')))).toEqual([false, true]);
  expect(changesOf(shown(place, at('b'), { isChange: false }))).toEqual([false, false]);
});

test('there are twelve at most: the one goes that nobody has looked at for the longest time', () => {
  const names = Array.from({ length: MOST_TABS }, (_, n) => `${n}*`);
  const full = shown(opened(...names), at('0'));
  const more = shown(full, at('new'), { isKept: true });
  expect(more.tabs).toHaveLength(MOST_TABS);
  expect(tabsOf(more)).toStartWith('0* <new*> 2*');
});

test('closed, the one before it is there again; without another there is none', () => {
  const place = opened('a*', 'b*', 'c*', 'a');
  expect(tabsOf(closed(place, at('a')))).toBe('b* <c*>');
  expect(tabsOf(closed(place, at('b')))).toBe('<a*> c*');
  const last = closed(opened('a'), at('a'));
  expect([tabsOf(last), openIn(last)]).toEqual(['', undefined]);
  // It is still one that was looked at.
  expect(last.seen).toHaveLength(1);
  // On a phone the way back leads to the list, and what is closed there opens nothing.
  expect(openIn(closed({ ...place, isOpen: false }, at('a')))).toBeUndefined();
  // One that was forgotten is better than none.
  expect(openIn(closed({ ...place, seen: place.seen.slice(0, 1) }, at('a')))).toBe(at('c'));
});

test('a folder with another name takes all with it that was open in it', () => {
  const place = unfold(opened('src/a*', 'srcs/b*', 'src/c*'), [at('src'), at('src/x')]);
  const now = moved({ ...place, dir: at('src') }, at('src'), at('lib/src'));
  expect(tabsOf(now)).toBe('lib/src/a* srcs/b* <lib/src/c*>');
  expect([now.dir, now.unfolded]).toEqual([
    at('lib/src'),
    [at('lib/src'), at('srcs'), at('lib/src/x')],
  ]);
  // Over one that was there: what had that name before is gone.
  expect(tabsOf(moved(opened('a*', 'b*'), at('b'), at('a')))).toBe('<a*>');
  expect(movedPath('/', '/a', '/b')).toBe('/');
});

test('what is gone leaves nothing behind, and the file before it is shown', () => {
  const now = gone(opened('b*', 'src/a*', 'src/c*'), at('src'));
  expect([tabsOf(now), now.seen.map(({ path }) => path), now.unfolded]).toEqual([
    '<b*>',
    [at('b')],
    [],
  ]);
  expect(fold(unfold(freshPlace(DIR), ['/a', '/b', '/c']), ['/a', '/c']).unfolded).toEqual(['/b']);
});
