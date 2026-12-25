// What the relay reads from its environment, once at the start.
import { randomBytes } from 'node:crypto';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { defineError } from '@ultimat3/core/page';

const Wrong = defineError<{ readonly name: string; readonly why: string }>({
  code: 'X_LOL_RELAY_CONFIG',
  title: 'the relay cannot start with this environment',
  offSocket: true,
  cause: (p) => `${p.name} ${p.why}`,
  fix: 'docker run -e RELAY_HOST=relay.example.com …   # every variable: web/packages/relay/README.md',
});

export interface Config {
  /** The public origin, `null`: found out from the public address. */
  readonly origin: string | null;
  /** The relay has its own certificate and answers on 80 and 443. */
  readonly tls: boolean;
  readonly port: number;
  readonly hub: string;
  readonly name: string | null;
  readonly data: string;
  readonly proxies: number;
  readonly lan: boolean;
  /** An ACME directory to ask for certificates instead of Let's Encrypt's own. */
  readonly acme: string | null;
  readonly password: string;
  readonly secret: string;
  readonly version: string;
}

export type Env = Readonly<Record<string, string | undefined>>;

const SECRET_LENGTH = 32;

/** Letters and digits in groups: it goes into a link as it is, and can be read to somebody. */
const newPassword = (): string => {
  const letters = 'abcdefghijkmnpqrstuvwxyz23456789'; // 32 of them, without l, o, 0 and 1
  const word = Array.from(randomBytes(20), (byte) => letters[byte % letters.length]).join('');
  return (word.match(/.{5}/g) ?? []).join('-');
};

const originOf = (name: string, text: string): string => {
  const url = URL.parse(text);
  if (url === null || !['https:', 'http:'].includes(url.protocol)) {
    throw new Wrong({ name, why: 'is no address: it looks like https://relay.example.com' });
  }
  return url.origin;
};

const numberOf = (env: Env, name: string, usual: number, most: number): number => {
  const text = env[name] || String(usual);
  const value = Number(text);
  if (!Number.isInteger(value) || value < 0 || value > most) {
    throw new Wrong({ name, why: `is ${text}, not a number from 0 to ${most}` });
  }
  return value;
};

const oneOf = <T extends string>(env: Env, name: string, values: readonly [T, T]): T => {
  const text = env[name] || values[0];
  const found = values.find((value) => value === text);
  if (found === undefined) throw new Wrong({ name, why: `is ${text}, not ${values.join(' or ')}` });
  return found;
};

/** From the environment, a file it names, or one made on the first start and kept in `data`. */
const secretOf = (env: Env, name: string, file: string, make: () => string): string => {
  const given = env[name];
  if (given !== undefined && given !== '') return given;
  const named = env[`${name}_FILE`];
  if (named !== undefined && named !== '') {
    const text = readFileSync(named, 'utf8').trim();
    if (text === '') throw new Wrong({ name: `${name}_FILE`, why: 'names an empty file' });
    return text;
  }
  try {
    writeFileSync(file, `${make()}\n`, { mode: 0o600, flag: 'wx' });
  } catch (thrown) {
    // There from the first start: the one that counts.
    if ((thrown as NodeJS.ErrnoException).code !== 'EEXIST') throw thrown;
  }
  return readFileSync(file, 'utf8').trim();
};

const acmeOf = (text: string | undefined): string | null => {
  if (text === undefined || text === '') return null;
  if (URL.parse(text)?.protocol !== 'https:') {
    throw new Wrong({
      name: 'RELAY_ACME_CA',
      why: 'is not the https address of an ACME directory',
    });
  }
  return text;
};

export const readConfig = (env: Env): Config => {
  const tls = oneOf(env, 'RELAY_TLS', ['auto', 'off']) === 'auto';
  const { RELAY_URL: url, RELAY_HOST: host, RELAY_NAME: name } = env;
  const origin = url
    ? originOf('RELAY_URL', url)
    : host
      ? originOf('RELAY_HOST', `https://${host}`)
      : null;
  if (origin === null && !tls) {
    throw new Wrong({ name: 'RELAY_HOST', why: 'is needed with RELAY_TLS=off' });
  }
  if (tls && origin !== null && new URL(origin).port !== '') {
    throw new Wrong({
      name: 'RELAY_HOST',
      why: 'has a port: with RELAY_TLS=auto it is always 443',
    });
  }
  const data = env.RELAY_DATA || '/data';
  mkdirSync(data, { recursive: true });
  const secret = secretOf(env, 'RELAY_SECRET', join(data, 'secret'), () =>
    randomBytes(SECRET_LENGTH).toString('base64'),
  );
  if (secret.length < SECRET_LENGTH) {
    throw new Wrong({ name: 'RELAY_SECRET', why: `is shorter than ${SECRET_LENGTH} characters` });
  }
  return {
    origin,
    tls,
    port: numberOf(env, 'PORT', 8080, 65535),
    hub: originOf('RELAY_HUB', env.RELAY_HUB || 'https://lol.developerz.ai'),
    name: name || null,
    data,
    proxies: numberOf(env, 'RELAY_PROXIES', 1, 10),
    lan: oneOf(env, 'RELAY_LAN', ['on', 'off']) === 'on',
    acme: acmeOf(env.RELAY_ACME_CA),
    password: secretOf(env, 'RELAY_PASSWORD', join(data, 'password'), newPassword),
    secret,
    version: env.BUILD_ID || 'dev',
  };
};

export const databaseOf = (config: Config): string => join(config.data, 'relay.db');

/** Read by the page: `web/apps/web/app/deck/nav/place.ts`. The host alone stands for https. */
export const joinLink = (hub: string, origin: string, password: string): string => {
  const { host, protocol } = new URL(origin);
  const address = protocol === 'https:' ? host : encodeURIComponent(origin);
  return `${hub}/deck#/join/${address}~${encodeURIComponent(password)}`;
};
