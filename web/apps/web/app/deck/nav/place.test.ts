import { describe, expect, test } from 'bun:test';
import { linkOf, type Place, placeOf } from './place';

describe('a link', () => {
  test.each([
    ['', 'fleet'],
    ['#/nowhere/at/all', 'fleet'],
    ['#/box/home', 'fleet'],
    ['#/session/home', 'fleet'],
    ['#/join/', 'fleet'],
    ['#/join/%E0%A4', 'fleet'],
    ['#/box/%E0%A4/x', 'fleet'],
    ['#/settings/nothing', 'settings'],
  ])('that cannot be read, %p, still opens the deck', (hash, at) => {
    expect(placeOf(hash).at).toBe(at as Place['at']);
  });

  const places: readonly (readonly [Place, string])[] = [
    [{ at: 'fleet' }, '#/'],
    [{ at: 'setup' }, '#/setup'],
    [{ at: 'box', box: 'home/b 1' }, '#/box/home/b%201'],
    [{ at: 'session', session: 'home/s.1' }, '#/session/home/s.1'],
    [{ at: 'session', session: 'home/s1', tab: 'term' }, '#/session/home/s1/term'],
    [{ at: 'session', session: 'home/s1', tab: 'home/s/2' }, '#/session/home/s1/s%2F2'],
    [{ at: 'settings' }, '#/settings'],
    [{ at: 'settings', section: 'key' }, '#/settings/key'],
    [{ at: 'join', address: 'relay.example.com:8443' }, '#/join/relay.example.com%3A8443'],
    [
      { at: 'join', address: 'relay.example.com', password: 'a~b/c' },
      '#/join/relay.example.com~a~b%2Fc',
    ],
  ];
  test.each(places)('%j is %s and back', (place, link) => {
    expect(linkOf(place)).toBe(link);
    expect(placeOf(link)).toEqual(place);
  });

  test('the first tab needs no name, and an empty password is none', () => {
    expect(linkOf({ at: 'session', session: 'r/s', tab: 'agent' })).toBe('#/session/r/s');
    expect(placeOf('#/session/r/s/agent')).toEqual({ at: 'session', session: 'r/s' });
    expect(placeOf('#/join/relay.example.com~')).toEqual({
      at: 'join',
      address: 'relay.example.com',
    });
  });
});
