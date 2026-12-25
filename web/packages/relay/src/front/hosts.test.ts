import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { hostsFor, remember } from './hosts';

const data = mkdtempSync(join(tmpdir(), 'relay-hosts-'));
afterAll(() => rmSync(data, { recursive: true }));

const says = (...answers: (string | null)[]) => {
  let asked = 0;
  return async () => {
    const answer = answers[asked];
    asked += 1;
    if (typeof answer !== 'string') throw new TypeError('offline');
    return new Response(answer);
  };
};
const NAMES = ['203-0-113-7.sslip.io', '203-0-113-7.nip.io', '203.0.113.7'];

test('the address is asked of a second one when the first gives none', async () => {
  const settings = { origin: null, data };
  expect(hostsFor(settings, says(null, null))).rejects.toThrow('nobody could say');
  expect(await hostsFor(settings, says('<html>', '203.0.113.7\n'))).toEqual(NAMES);
  expect(await hostsFor(settings, says(null, '203.0.113.7'))).toEqual(NAMES);
});

test('a host that was given is the only one', async () => {
  const settings = { origin: 'https://relay.example.com', data };
  expect(await hostsFor(settings, says())).toEqual(['relay.example.com']);
});

test('the name a relay got stays, until the machine has another address', async () => {
  const settings = { origin: null, data };
  remember(data, '203-0-113-7.nip.io');
  expect(await hostsFor(settings, says('203.0.113.7'))).toEqual(['203-0-113-7.nip.io']);
  expect(await hostsFor(settings, says(null, null))).toEqual(['203-0-113-7.nip.io']);
  expect((await hostsFor(settings, says('203.0.113.8')))[0]).toBe('203-0-113-8.sslip.io');
});
