import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { databaseOf, type Env, joinLink, readConfig } from './config';

const home = mkdtempSync(join(tmpdir(), 'relay-config-'));
afterAll(() => rmSync(home, { recursive: true }));

const SECRET = 'x'.repeat(32);
const read = (env: Env) => readConfig({ RELAY_DATA: join(home, 'data'), ...env });

test('says which variable is wrong', () => {
  const wrong: readonly [Env, string][] = [
    [{ RELAY_TLS: 'off' }, 'RELAY_HOST is needed'],
    [{ RELAY_TLS: 'yes' }, 'RELAY_TLS is yes, not auto or off'],
    [{ RELAY_HOST: 'a b' }, 'RELAY_HOST is no address'],
    [{ RELAY_HOST: 'a.example.com:8443' }, 'RELAY_HOST has a port'],
    [{ RELAY_URL: 'ftp://a.example.com' }, 'RELAY_URL is no address'],
    [{ PORT: '99999' }, 'PORT is 99999'],
    [{ RELAY_PROXIES: 'one' }, 'RELAY_PROXIES is one'],
    [{ RELAY_SECRET: 'short' }, 'RELAY_SECRET is shorter'],
    [{ RELAY_LAN: 'maybe' }, 'RELAY_LAN is maybe'],
    [{ RELAY_ACME_CA: 'staging' }, 'RELAY_ACME_CA is not the https address'],
  ];
  for (const [env, why] of wrong) expect(() => read(env)).toThrow(why);
  const empty = join(home, 'empty');
  writeFileSync(empty, '\n');
  expect(() => read({ RELAY_PASSWORD_FILE: empty })).toThrow('names an empty file');
  expect(() => read({ RELAY_SECRET_FILE: join(home, 'none') })).toThrow('ENOENT');
  expect(() => read({ RELAY_DATA: '/proc/none' })).toThrow();
});

test('needs nothing on a machine of its own, and keeps what it made', () => {
  const first = read({});
  expect(first).toMatchObject({
    origin: null,
    tls: true,
    port: 8080,
    hub: 'https://lol.developerz.ai',
    name: null,
    proxies: 1,
    lan: true,
    acme: null,
    version: 'dev',
  });
  expect(first.password).toMatch(/^[a-z2-9]{5}(-[a-z2-9]{5}){3}$/);
  expect(Buffer.from(first.secret, 'base64')).toHaveLength(32);
  const file = join(home, 'data', 'secret');
  expect(statSync(file).mode & 0o777).toBe(0o600);
  expect(readFileSync(file, 'utf8')).toBe(`${first.secret}\n`);
  expect(read({})).toEqual(first);
  expect(databaseOf(first)).toBe(join(home, 'data', 'relay.db'));
});

test('behind an ingress everything comes from outside', () => {
  const secret = join(home, 'secret-file');
  writeFileSync(secret, `${SECRET}\n`);
  const config = read({
    RELAY_DATA: join(home, 'other'),
    RELAY_TLS: 'off',
    RELAY_URL: 'https://relay.example.com:8443/',
    RELAY_HUB: 'http://localhost:4300',
    RELAY_NAME: 'ours',
    RELAY_PASSWORD: 'pw',
    RELAY_SECRET_FILE: secret,
    RELAY_LAN: 'off',
    RELAY_ACME_CA: 'https://acme-staging-v02.api.letsencrypt.org/directory',
    RELAY_PROXIES: '2',
    PORT: '9000',
    BUILD_ID: 'abc',
  });
  expect(config).toEqual({
    origin: 'https://relay.example.com:8443',
    tls: false,
    port: 9000,
    hub: 'http://localhost:4300',
    name: 'ours',
    data: join(home, 'other'),
    proxies: 2,
    lan: false,
    acme: 'https://acme-staging-v02.api.letsencrypt.org/directory',
    password: 'pw',
    secret: SECRET,
    version: 'abc',
  });
  expect(() => statSync(join(home, 'other', 'secret'))).toThrow();
});

test('the join link names the host alone, a port where there is one', () => {
  const link = (origin: string, password: string) =>
    joinLink('https://h.example.com', origin, password);
  expect(link('https://relay.example.com', 'ab-1')).toBe(
    'https://h.example.com/deck#/join/relay.example.com~ab-1',
  );
  expect(link('https://relay.example.com:8443', 'a b/~')).toBe(
    'https://h.example.com/deck#/join/relay.example.com:8443~a%20b%2F~',
  );
  expect(link('http://localhost:4100', 'x')).toContain('/join/http%3A%2F%2Flocalhost%3A4100~x');
});
