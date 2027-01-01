import { expect, test } from 'bun:test';
import { addressOf, hostBeside } from './address';
import { favicon } from './favicon';
import { isApple, keyNames } from './key-names';
import { levelOf } from './level';
import { tabStep } from './tab-step';
import { webPage } from './web-page';

test('arrows walk tabs round and round, other keys do nothing', () => {
  expect(tabStep('ArrowRight', 0, 0)).toBeUndefined();
  expect(tabStep('a', 1, 3)).toBeUndefined();
  expect(tabStep('ArrowRight', 2, 3)).toBe(0);
  expect(tabStep('ArrowLeft', 0, 3)).toBe(2);
  expect(tabStep('Home', 2, 3)).toBe(0);
  expect(tabStep('End', 0, 3)).toBe(2);
});

test('keys are named as on the keyboard in front of one', () => {
  expect(isApple('Linux x86_64')).toBe(false);
  expect(isApple('MacIntel')).toBe(true);
  expect(keyNames('mod+k', false)).toBe('Ctrl K');
  expect(keyNames('mod+k', true)).toBe('⌘K');
  expect([keyNames('delete', false), keyNames('delete', true)]).toEqual(['Del', '⌫']);
});

test('a meter is loud only when it is time', () => {
  expect([null, 79, 80, 85, 86].map(levelOf)).toEqual(['calm', 'calm', 'high', 'high', 'bad']);
});

test('the browser’s tab is yellow only while something needs a person', () => {
  expect(decodeURIComponent(favicon(true))).toContain('#ffe14a');
  expect(decodeURIComponent(favicon(false))).not.toContain('#ffe14a');
});

test('only a web page is a link, whatever a relay sends', () => {
  for (const bad of [
    'javascript:alert(1)',
    ' JavaScript:alert(1)',
    'data:text/html,x',
    '/deck',
    '',
  ])
    expect(webPage(bad)).toBeUndefined();
  expect(webPage('https://github.com/login/device')).toBe('https://github.com/login/device');
  expect(webPage('http://203.0.113.7:3000/x')).toBe('http://203.0.113.7:3000/x');
});

test('a server is written as after ssh, its port only when it is another one', () => {
  expect(addressOf({ user: 'root', host: '203.0.113.7', port: 22 })).toBe('root@203.0.113.7');
  expect(addressOf({ user: 'me', host: 'box-1.example.com', port: 2222 })).toBe(
    'me@box-1.example.com:2222',
  );
  expect(addressOf({ user: 'me', host: '2001:db8::1', port: 22 })).toBe('me@2001:db8::1');
  expect(addressOf({ user: 'me', host: '2001:db8::1', port: 23 })).toBe('me@[2001:db8::1]:23');
  // Not twice for a server that nobody has given a name.
  const host = 'box-1.example.com';
  expect([hostBeside({ name: 'one', host }), hostBeside({ name: host, host })]).toEqual([
    host,
    undefined,
  ]);
});
