// Caddy as a child: its config, its process, and what it says about certificates.
import { isIPv4 } from 'node:net';

export interface Site {
  /** A name, or a bare IPv4 address. */
  readonly host: string;
  readonly port: number;
  readonly storage: string;
  /** Another ACME directory than Let's Encrypt's own, as its staging one. */
  readonly acme: string | null;
}

/** Caddy sets `X-Forwarded-For` itself and drops what the client sent. */
export const caddyfile = ({ host, port, storage, acme }: Site): string => {
  const bare = isIPv4(host);
  const directory = acme === null ? '' : JSON.stringify(acme);
  const lines = [
    '{',
    '\tadmin off',
    '\tpersist_config off',
    `\tstorage file_system ${JSON.stringify(storage)}`,
    ...(acme === null ? [] : [`\tacme_ca ${directory}`]),
    // A browser names no server in the handshake when it goes to an address.
    ...(bare ? [`\tdefault_sni ${host}`] : []),
    '\tlog {',
    '\t\toutput stderr',
    '\t\tformat json',
    '\t}',
    '}',
    `${host} {`,
    // Certificates for an address are only given for six days.
    ...(bare
      ? [`\ttls {`, `\t\tissuer acme ${directory} {`, '\t\t\tprofile shortlived', '\t\t}', '\t}']
      : []),
    `\treverse_proxy 127.0.0.1:${port}`,
    '}',
    '',
  ];
  return lines.join('\n').replace('acme  {', 'acme {');
};

export interface Refusal {
  /** What a person reads: what is wrong, and what to do. */
  readonly why: string;
  /** Another name for the same machine would be refused as well. */
  readonly machine: boolean;
}

/** Steps on the way to a refusal: `will retry` says it once, with the reason. */
const SUMMED_UP = new Set([
  'challenge failed',
  'validating authorization',
  'could not get certificate from issuer',
]);

/** An authority may call a closed port `unauthorized`, too: then only its words tell. */
const CLOSED = /failed to connect|during connect|connection refused|no route to host/i;

const refusalOf = (host: string, error: string): Refusal => {
  const type = CLOSED.test(error)
    ? 'connection'
    : /urn:ietf:params:acme:error:(\w+)/.exec(error)?.[1];
  switch (type) {
    case 'rateLimited':
      return {
        why: `no certificate for ${host}: too many were given for this name or its domain`,
        machine: false,
      };
    case 'connection':
      return {
        why: `no certificate for ${host}: nobody gets through to this machine from outside. Open ports 80 and 443 in the firewall of your provider`,
        machine: true,
      };
    case 'dns':
      return {
        why: `no certificate for ${host}: this name leads nowhere. Point it at this machine`,
        machine: false,
      };
    case 'unauthorized':
      return {
        why: `no certificate for ${host}: another machine or program answers there. Point the name at this machine, and let nothing else have ports 80 and 443`,
        machine: false,
      };
    default:
      return { why: `no certificate for ${host}: ${error.slice(0, 300)}`, machine: false };
  }
};

export interface Said {
  /** One line for the log, `null` for what is not worth one. */
  readonly line: string | null;
  /** Caddy asked everybody it knows and got no certificate. It asks again by itself, later. */
  readonly refusal: Refusal | null;
}

/** Reads a line of Caddy's log. */
export const readSaid = (host: string, text: string): Said => {
  let entry: { level?: unknown; msg?: unknown; error?: unknown };
  try {
    entry = JSON.parse(text) ?? {};
  } catch {
    return {
      line: text.trim() === '' ? null : `caddy: ${text.trim().slice(0, 500)}`,
      refusal: null,
    };
  }
  const { level, msg } = entry;
  const error = typeof entry.error === 'string' ? entry.error : '';
  if (msg === 'will retry' && error !== '') {
    const refusal = refusalOf(host, error);
    return { line: refusal.why, refusal };
  }
  const counts = level === 'error' || level === 'fatal';
  if (!counts || SUMMED_UP.has(String(msg))) return { line: null, refusal: null };
  return { line: `caddy: ${String(msg)} ${error}`.trim().slice(0, 500), refusal: null };
};
