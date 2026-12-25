import { expect, test } from 'bun:test';
import { cleanKey, nameFor, PRESETS, presetOf, readUrl } from './presets';

test('a router and an address of one’s own have no preset', () => {
  expect(presetOf('router')).toBeUndefined();
  expect(presetOf('other')).toBeUndefined();
  expect(presetOf('zai')?.label).toBe('z.ai');
});

test('every preset has an https address and a page for keys', () => {
  for (const { url, keys } of PRESETS) {
    expect(new URL(url).protocol).toBe('https:');
    expect(new URL(keys).protocol).toBe('https:');
  }
});

test('a key is one word, whatever came along with it', () => {
  expect(cleanKey(' sk-or-v1-\n12\u200b34 \t')).toBe('sk-or-v1-1234');
});

test('a provider is called after its host', () => {
  expect(nameFor('https://api.example.com/v1', [])).toBe('example');
  expect(nameFor('router.example.com', ['router'])).toBe('router-2');
  expect(nameFor('http://127.0.0.1:8000', [])).toBe('local');
  expect(nameFor('http://localhost:11434/v1', ['local', 'local-2'])).toBe('local-3');
  expect(nameFor('no address', [])).toBe('local');
});

test('an address is made whole, or it is none', () => {
  expect(readUrl('')).toBeUndefined();
  expect(readUrl('my provider')).toBeUndefined();
  expect(readUrl('javascript://x')).toBeUndefined();
  expect(readUrl(' api.example.com/v1 ')).toBe('https://api.example.com/v1');
  expect(readUrl('http://203.0.113.7:8000')).toBe('http://203.0.113.7:8000');
  // Nothing on the server itself has a certificate.
  expect(readUrl('localhost:11434/v1')).toBe('http://localhost:11434/v1');
});
