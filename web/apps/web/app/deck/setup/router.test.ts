import { expect, test } from 'bun:test';
import type { Provider } from '@web/protocol';
import { originOf, signedIn } from './router';

const router = (over: Partial<Provider> = {}): Provider => ({
  name: 'router',
  url: 'https://router.example.com/v1',
  key: '4f2a',
  sort: null,
  models: 6,
  addedAt: 1,
  ...over,
});

test('the same list sent again signs nobody in', () => {
  const before = [router()];
  const waiting = { asked: 'router.example.com', before };
  expect(signedIn([router()], waiting)).toBeUndefined();
  expect(signedIn([router(), router({ name: 'x', url: 'https://api.example.com' })], waiting)).toBe(
    undefined,
  );
});

test('a new router, or a new key at a known one, ends the wait', () => {
  const asked = ' https://router.example.com/ ';
  expect(signedIn([router()], { asked, before: [] })?.name).toBe('router');
  const renewed = signedIn([router({ key: 'beef' })], { asked, before: [router()] });
  expect(renewed?.key).toBe('beef');
});

test('an address is compared by its origin, and one that is none by its letters', () => {
  expect(originOf('router.example.com/v1/')).toBe('https://router.example.com');
  expect(originOf('http://localhost:4000/x')).toBe('http://localhost:4000');
  expect(originOf(' not an address ')).toBe('not an address');
});
