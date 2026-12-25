import { expect, unitTest } from '@ultimat3/testing';
import { send } from '../../test/pipeline';
import { jwksRoute } from '../keys/routes';
import { joinRoute, RELAY_SCRIPT, relayScriptRoute } from './routes';

const request = send([joinRoute, jwksRoute, relayScriptRoute]);

unitTest('the installer is a script to read, byte for byte the relay’s own', async () => {
  const answer = await request('/relay.sh');
  expect(answer.status).toBe(200);
  expect(answer.headers.get('content-type')).toStartWith('text/plain');
  const body = await answer.text();
  expect(body).toBe(await Bun.file(RELAY_SCRIPT).text());
  expect(body).toStartWith('#!/bin/sh');
});

unitTest(
  'a join link goes on to the deck, and names no fragment that would replace its own',
  async () => {
    const answer = await request('/join');
    expect(answer.status).toBe(302);
    expect(answer.headers.get('location')).toBe('/deck');
  },
);

unitTest('any relay may read the public keys, and keep them for five minutes', async () => {
  const answer = await request('/.well-known/jwks.json');
  expect(answer.headers.get('access-control-allow-origin')).toBe('*');
  expect(answer.headers.get('cache-control')).toContain('max-age=300');
  const { keys } = (await answer.json()) as { keys: Record<string, string>[] };
  expect(keys).toHaveLength(1);
  expect(keys[0]).not.toHaveProperty('d');
});
