// The address and the name of a provider, by lol's own rules (src/lol/provider/endpoint.cpp,
// src/lol/app/init.cpp), as both end up in its config file.
import { isIP } from 'node:net';
import { refuse } from '../problem';

const NAME = /^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)?$/;
const RESERVED = new Set(['search', 'fallback']);
const VERSION = /^v\d[A-Za-z0-9]*$/;

const bare = (url: URL): string => url.hostname.replace(/^\[(.*)\]$/, '$1');

/** On the machine that asks: for a provider that is the server lol runs on, not the relay. */
export const isLocal = (url: URL): boolean => {
  const host = bare(url);
  return host === 'localhost' || host === '::1' || (isIP(host) === 4 && host.startsWith('127.'));
};

/** `https://` unless another scheme is typed; `http://` only for a model on the server itself. */
export const readAddress = (typed: string): URL => {
  const text = typed.trim();
  const url = URL.parse(/^[a-z][a-z0-9+.-]*:\/\//i.test(text) ? text : `https://${text}`);
  if (url === null || bare(url) === '') {
    throw refuse(
      'invalid',
      'This is not an address.',
      'It looks like https://openrouter.ai/api/v1.',
    );
  }
  if (url.username !== '' || url.password !== '') {
    throw refuse('invalid', 'Leave the user and the password out of the address.');
  }
  if (url.protocol !== 'https:' && !(url.protocol === 'http:' && isLocal(url))) {
    throw refuse(
      'invalid',
      'The address must start with https://: over plain http anybody on the way could read the key.',
      'http:// works for a model on the server itself, at localhost.',
    );
  }
  url.hash = '';
  return url;
};

/** As it is stored: no slash at the end that nobody typed. */
export const written = (url: URL): string =>
  url.pathname === '/' && url.search === '' ? url.origin : url.href.replace(/\/+$/, '');

/** `path` under the API's root, which has a version in it or gets `/v1`. */
export const apiUrl = (base: URL, path: string): string => {
  const root = base.pathname.replace(/\/+$/, '');
  const versioned = root.split('/').some((part) => VERSION.test(part));
  return `${base.origin}${root}${versioned ? '' : '/v1'}${path}${base.search}`;
};

export const isOpenRouter = (url: URL): boolean =>
  url.hostname === 'openrouter.ai' || url.hostname.endsWith('.openrouter.ai');

/** Why this name cannot stand beside the others, `null` when it can. */
const problemOf = (name: string, taken: readonly string[]): string | null => {
  if (!NAME.test(name)) return 'A name is made of letters, digits, - and _, with one dot at most.';
  const wanted = name.toLowerCase();
  const [profile = '', rest] = wanted.split('.');
  if (RESERVED.has(profile) || profile === 'env') return `lol keeps the name ${name} for itself.`;
  for (const other of taken) {
    const [theirs = '', their] = other.toLowerCase().split('.');
    if (theirs === profile && (rest === undefined) !== (their === undefined)) {
      return `${name} would clash with ${other}: a group and a provider cannot share a name.`;
    }
  }
  return null;
};

export const checkName = (name: string, others: readonly string[]): void => {
  const problem = problemOf(name, others);
  if (problem !== null) throw refuse('invalid', problem);
};

/** After the first word of the host that says something, numbered when that is taken. */
export const nameFor = (url: URL, taken: readonly string[]): string => {
  const host = bare(url);
  const word =
    isIP(host) !== 0 || isLocal(url)
      ? 'local'
      : (host.replace(/^(api|www)\.(?=.*\.)/, '').split('.')[0] ?? 'local');
  const lower = new Set(taken.map((name) => name.toLowerCase()));
  for (let number = 1; ; number += 1) {
    const name = number === 1 ? word : `${word}-${number}`;
    if (!lower.has(name.toLowerCase()) && problemOf(name, taken) === null) return name;
    if (number > taken.length + 1) return `${word}-${number}`;
  }
};
