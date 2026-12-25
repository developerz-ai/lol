import { expect, test } from 'bun:test';
import { reachesLocal, readJoin } from './join-link';

test('what is neither a link nor an address', () => {
  for (const text of ['', 'my relay', 'https://relay.example.com/some/page', 'http://x.example']) {
    expect(readJoin(text, false)).toBeNull();
  }
  expect(readJoin('https://lol.developerz.ai/deck#/join/', false)).toBeNull();
  expect(readJoin('https://lol.developerz.ai/deck#/join/not%20a%20host~x', false)).toBeNull();
});

test('the link a relay prints', () => {
  expect(
    readJoin(' https://lol.developerz.ai/deck#/join/relay.example.com:8443~ab-1%2F~ \n', false),
  ).toEqual({ address: 'relay.example.com:8443', password: 'ab-1/~' });
  expect(readJoin('https://lol.developerz.ai/deck#/join/relay.example.com', false)).toEqual({
    address: 'relay.example.com',
  });
});

test('an address alone', () => {
  expect(readJoin('relay.example.com', false)).toEqual({ address: 'relay.example.com' });
  expect(readJoin('http://localhost:4100', true)).toEqual({ address: 'http://localhost:4100' });
  expect(readJoin('http://localhost:4100', false)).toBeNull();
});

test('only a page of this machine reaches a relay on it without https', () => {
  expect(reachesLocal({ hostname: 'localhost' })).toBe(true);
  expect(reachesLocal({ hostname: 'lol.developerz.ai' })).toBe(false);
});
