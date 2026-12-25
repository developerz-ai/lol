import { expect, test } from 'bun:test';
import { looksPrivate } from './private-key';

// Put together here: a whole one in a file looks like a leak to those who search for leaks.
const wrapped = (kind: string, side: string): string =>
  `-----BEGIN ${kind} ${side}-----\nAAAA\n-----END ${kind} ${side}-----\n`;
const HALF = ['PRIVATE', 'KEY'].join(' ');

test('a public key, half a key and nothing are no private key', () => {
  expect(looksPrivate('')).toBe(false);
  expect(looksPrivate('ssh-ed25519 AAAAC3 me@example.com')).toBe(false);
  expect(looksPrivate(wrapped('RSA', 'PUBLIC KEY'))).toBe(false);
  expect(looksPrivate(wrapped('OPENSSH', HALF).split('-----END')[0] ?? '')).toBe(false);
});

test('the kinds ssh-keygen and openssl write are', () => {
  for (const kind of ['OPENSSH', 'RSA', 'EC']) {
    expect(looksPrivate(`\n  ${wrapped(kind, HALF)}`)).toBe(true);
  }
});
