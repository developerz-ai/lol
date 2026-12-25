import { expect, test } from 'bun:test';
import { problemIn } from './problem';
import { dialWith, networkOf, whereIs } from './reach';

test('an address of the relay itself is never reached, however it is written', () => {
  for (const address of [
    '0.0.0.0',
    '127.0.0.1',
    '127.9.9.9',
    '169.254.169.254',
    '224.0.0.1',
    '255.255.255.255',
    '::',
    '::1',
    'fe80::1',
    'fe80::1%eth0',
    'ff02::1',
    '::ffff:127.0.0.1',
    '::ffff:7f00:1',
    '::127.0.0.1',
    '64:ff9b::7f00:1',
    '2002:7f00:1::',
  ]) {
    expect([address, whereIs(address)]).toEqual([address, 'never']);
  }
});

test('a private network is told apart from the public one', () => {
  for (const address of ['10.0.0.1', '172.31.0.1', '192.168.1.1', '100.64.0.1', 'fd00::1']) {
    expect([address, whereIs(address)]).toEqual([address, 'lan']);
  }
  expect(whereIs('::ffff:10.0.0.1')).toBe('lan');
  for (const address of ['203.0.113.7', '172.32.0.1', '100.128.0.1', '2001:db8::1']) {
    expect([address, whereIs(address)]).toEqual([address, 'public']);
  }
});

test('an IPv6 address counts as its network, an IPv4 one inside it as itself', () => {
  expect(networkOf('203.0.113.7')).toBe('203.0.113.7');
  expect(networkOf('::ffff:203.0.113.7')).toBe('203.0.113.7');
  expect(networkOf('2001:db8:1:2:3:4:5:6')).toBe('2001:db8:1:2::/64');
  expect(networkOf('2001:DB8:1:2::9')).toBe('2001:db8:1:2::/64');
  expect(networkOf('unknown')).toBe('unknown');
});

const names: Readonly<Record<string, readonly string[]>> = {
  'box.example.com': ['2001:db8::1', '203.0.113.7'],
  'six.example.com': ['2001:db8::1'],
  'trap.example.com': ['203.0.113.7', '127.0.0.1'],
  'home.example.com': ['192.168.1.4'],
  'empty.example.com': [],
};
const resolve = async (host: string) => {
  const found = names[host];
  if (found === undefined) throw new TypeError('ENOTFOUND');
  return found;
};

const outcome = async (host: string, allowLan: boolean): Promise<string | undefined> => {
  try {
    return await dialWith(allowLan, resolve)(host);
  } catch (thrown) {
    return problemIn(thrown)?.code;
  }
};

test('a name is refused for where it leads', async () => {
  expect(await outcome('trap.example.com', true)).toBe('not_reachable');
  expect(await outcome('home.example.com', false)).toBe('not_reachable');
  expect(await outcome('nothing.example.com', true)).toBe('no_such_host');
  expect(await outcome('empty.example.com', true)).toBe('no_such_host');
  expect(await outcome('[::1]', true)).toBe('not_reachable');
});

test('what is reached is the address that was looked at, IPv4 first', async () => {
  expect(await outcome('box.example.com', false)).toBe('203.0.113.7');
  expect(await outcome('six.example.com', false)).toBe('2001:db8::1');
  expect(await outcome('home.example.com', true)).toBe('192.168.1.4');
  expect(await outcome('[2001:db8::2]', false)).toBe('2001:db8::2');
});
