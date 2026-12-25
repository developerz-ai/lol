import { expect, test } from 'bun:test';
import { addressOf, readServers, unknownOf } from './servers';

const one = (text: string) => readServers(text).servers[0];

test('what is no address is given back as it was typed', () => {
  const wrong = [
    'root@',
    'three words here',
    '203.0.113',
    '203.0.113.700',
    'root@box:0',
    'root@box:99999',
    'root@-box',
    'ro ot@box extra',
    'ssh -p',
  ];
  for (const line of wrong) {
    expect(readServers(line)).toEqual({ servers: [], wrong: [line] });
  }
  expect(readServers('')).toEqual({ servers: [], wrong: [] });
  expect(readServers(' \n# box-1\n')).toEqual({ servers: [], wrong: [] });
});

test('an address, with what is left out as a fresh server has it', () => {
  expect(one('203.0.113.7')).toEqual({ host: '203.0.113.7', port: 22, user: 'root' });
  expect(one('ubuntu@box-1.example.com:2222')).toEqual({
    host: 'box-1.example.com',
    port: 2222,
    user: 'ubuntu',
  });
  expect(one('ssh://me@box-1.example.com/')).toEqual({
    host: 'box-1.example.com',
    port: 22,
    user: 'me',
  });
  expect(one('root@203.0.113.7 shop')?.name).toBe('shop');
});

test('IPv6, bare and with a port', () => {
  expect(one('root@2001:db8::1')).toEqual({ host: '2001:db8::1', port: 22, user: 'root' });
  expect(one('[2001:db8::1]:2222')).toEqual({ host: '2001:db8::1', port: 2222, user: 'root' });
  expect(readServers('2001:db8:::zz').wrong).toHaveLength(1);
});

test('the line somebody types at a shell', () => {
  const server = { host: '203.0.113.7', port: 2222, user: 'deploy' };
  expect(one('ssh -p 2222 deploy@203.0.113.7')).toEqual(server);
  expect(one('ssh deploy@203.0.113.7 -p2222')).toEqual(server);
  expect(one('ssh -i ./id_ed25519 -l deploy -p 2222 -A 203.0.113.7')).toEqual(server);
});

test('several at once, each once', () => {
  const read = readServers(`
    root@203.0.113.7
    203.0.113.7, root@203.0.113.8; nonsense!
    ubuntu@203.0.113.7  # the same machine, another user
  `);
  expect(read.servers.map(addressOf)).toEqual([
    'root@203.0.113.7',
    'root@203.0.113.8',
    'ubuntu@203.0.113.7',
  ]);
  expect(read.wrong).toEqual(['nonsense!']);
});

test('a piece of an ssh config', () => {
  const read = readServers(`
Host *
  ServerAliveInterval 30
Host shop www
  HostName 203.0.113.7
  User deploy
  Port 2222
  IdentityFile /keys/id_ed25519
host = box-2.example.com
Host broken
  HostName not_a_host
`);
  expect(read.servers).toEqual([
    { host: '203.0.113.7', port: 2222, user: 'deploy', name: 'shop' },
    { host: 'box-2.example.com', port: 22, user: 'root' },
  ]);
  expect(read.wrong).toEqual(['Host broken']);
  expect(readServers('HostName 203.0.113.9 is what I have').servers).toEqual([]);
});

test('one that is on the list already is not added again', () => {
  const { servers } = readServers('root@BOX-1.example.com\nroot@203.0.113.8');
  expect(unknownOf(servers, [{ host: 'box-1.example.com', port: 22, user: 'root' }])).toEqual([
    { host: '203.0.113.8', port: 22, user: 'root' },
  ]);
});

test('an address as one writes it', () => {
  expect(addressOf({ host: '2001:db8::1', port: 22, user: 'root' })).toBe('root@2001:db8::1');
  expect(addressOf({ host: '2001:db8::1', port: 2222, user: 'root' })).toBe(
    'root@[2001:db8::1]:2222',
  );
});
