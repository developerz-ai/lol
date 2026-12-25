import { expect, test } from 'bun:test';
import { keyCommand, publicKeyLine } from './key-command';
import type { Server } from './servers';

const KEY = 'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIKg/x+Y= lol-relay';
const BOX: Server = { host: '203.0.113.7', port: 22, user: 'root' };
/** What a shell would run, open or read as an option, wherever it is put. */
const TRICKS = [
  '$(reboot)',
  '`reboot`',
  "'; reboot; '",
  '"; reboot; "',
  '\nreboot',
  '\r\nreboot',
  ';reboot',
  '&reboot',
  '|reboot',
  '>file',
  '$HOME',
  '\\',
  '\u001b[201~',
  '\u202e',
];

test('a key that is more than a key makes no line', () => {
  for (const trick of TRICKS) {
    for (const key of [
      `ssh-ed25519${trick} AAAAC3Nz lol`,
      `${trick}ssh-ed25519 AAAAC3Nz lol`,
      `ssh-ed25519 AAAA${trick}C3Nz`,
      `command="reboot" ssh-ed25519 AAAA${trick}C3Nz`,
    ]) {
      expect({ key, line: keyCommand(key, [BOX]) }).toEqual({ key, line: undefined });
    }
  }
  const two = 'ssh-ed25519 AAAAC3Nz\nssh-ed25519 AAAAother';
  for (const none of ['', 'ssh-ed25519', 'ssh-dss AAAA', two, null, undefined, 7, [KEY]]) {
    expect(keyCommand(none, [])).toBeUndefined();
  }
});

test('an address that is more than an address makes no line', () => {
  const bad = (part: object): Server => ({ ...BOX, ...part }) as Server;
  for (const trick of [...TRICKS, ' x']) {
    for (const server of [
      bad({ host: `203.0.113.7${trick}` }),
      bad({ host: `box-1${trick}.example.com` }),
      bad({ host: `::1]/${trick}#[` }),
      bad({ host: `2001:db8::1${trick}` }),
      bad({ user: `root${trick}` }),
      bad({ port: `22${trick}` }),
    ]) {
      expect({ server, line: keyCommand(KEY, [BOX, server]) }).toEqual({ server, line: undefined });
    }
  }
  for (const server of [
    bad({ user: '-oProxyCommand=reboot' }),
    bad({ user: 'root$' }),
    bad({ user: '' }),
    bad({ user: ['root'] }),
    bad({ host: '-oProxyCommand=reboot' }),
    bad({ host: ['203.0.113.7'] }),
    bad({ host: null }),
    bad({ port: '2222' }),
    bad({ port: 0 }),
    bad({ port: 22.5 }),
  ]) {
    expect({ server, line: keyCommand(KEY, [server]) }).toEqual({ server, line: undefined });
  }
});

test('the comment is ours, whatever the relay wrote there', () => {
  expect(publicKeyLine(`ssh-ed25519 AAAAC3Nz lol'"$(reboot)`)).toBe(
    'ssh-ed25519 AAAAC3Nz lol-relay',
  );
  expect(keyCommand(`ssh-ed25519 AAAAC3Nz lol'"$(reboot)`, [])).toContain(
    "echo 'ssh-ed25519 AAAAC3Nz lol-relay' >>",
  );
});

test('for a named server it is run from one’s own machine, one line each', () => {
  const lines = (
    keyCommand(KEY, [BOX, { host: '2001:db8::1', port: 2222, user: 'ubuntu' }]) ?? ''
  ).split('\n');
  expect(lines).toHaveLength(2);
  expect(lines[0]).toStartWith('ssh root@203.0.113.7 "cd && mkdir -p .ssh && ');
  expect(lines[0]).toEndWith('authorized_keys"');
  expect(lines[1]).toStartWith('ssh -p 2222 ubuntu@2001:db8::1 "');
});

test('keys of every kind that sshd takes from a relay', () => {
  for (const type of ['ssh-ed25519', 'ssh-rsa', 'ecdsa-sha2-nistp256', 'ecdsa-sha2-nistp521']) {
    expect(publicKeyLine(` ${type} AAAA+/9== somebody at home \n`)).toBe(
      `${type} AAAA+/9== lol-relay`,
    );
  }
});
