import { expect, unitTest } from '@ultimat3/testing';
import { relayAddress, relayName } from './relay-address';

unitTest('what cannot be a relay is refused', () => {
  const wrong = [
    '',
    '   ',
    'http://relay.example.com',
    'http://localhost.example.com',
    'ftp://relay.example.com',
    'javascript:alert(1)',
    'https://relay.example.com/path',
    'https://relay.example.com/?a=1',
    'https://relay.example.com/#a',
    'https://me:secret@relay.example.com',
    'https://',
    'two words',
  ];
  for (const typed of wrong) {
    expect({ typed, address: relayAddress(typed, true) }).toEqual({ typed, address: null });
  }
});

unitTest('a relay on this machine speaks http only where that is allowed', () => {
  expect(relayAddress('http://localhost:4100', false)).toBeNull();
  expect(relayAddress('http://localhost:4100', true)).toBe('http://localhost:4100');
  expect(relayAddress('http://127.0.0.1:4100/', true)).toBe('http://127.0.0.1:4100');
});

unitTest('one relay has one spelling', () => {
  for (const typed of [
    'relay.example.com',
    ' https://relay.example.com ',
    'https://Relay.Example.com/',
    'https://relay.example.com:443',
  ]) {
    expect(relayAddress(typed, false)).toBe('https://relay.example.com');
  }
  // A relay on a server without a name has a certificate for its number.
  expect(relayAddress('203.0.113.7', false)).toBe('https://203.0.113.7');
  expect(relayAddress('relay.example.com:8443', false)).toBe('https://relay.example.com:8443');
  expect(relayName('https://relay.example.com:8443')).toBe('relay.example.com:8443');
});
