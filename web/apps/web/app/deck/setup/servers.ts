// Servers as people have them at hand: an address, a line they type at a shell, a piece of their
// ssh config. One or many at once.

export interface Server {
  readonly host: string;
  readonly port: number;
  readonly user: string;
  /** From an ssh config, or a word after the address. */
  readonly name?: string;
}

export interface Servers {
  readonly servers: readonly Server[];
  /** What could not be read, as it was typed. */
  readonly wrong: readonly string[];
}

const PORT = 22;
/** Who a fresh server lets in. */
const USER = 'root';

const NAME = /^(?!-)[a-z0-9-]{1,63}(?<!-)(\.(?!-)[a-z0-9-]{1,63}(?<!-))*\.?$/i;
const NUMBERS = /^\d+(\.\d+)*$/;
const LOGIN = /^[a-z_][a-z0-9_.-]*$/i;
/** What an IPv6 address is written with. A URL alone would also take `::1]/$(…)#[`. */
const COLONS = /^[0-9a-f:.]+$/i;
/** The words of an ssh config that say something here; the rest of a block is passed over. */
const CONFIG = /^\s*(host|hostname|user|port)(?:\s*=\s*|\s+)(.+?)\s*$/i;
const CONFIG_BEGINS = /^\s*host(?:\s*=\s*|\s+)\S/i;

const isHost = (host: string): boolean => {
  if (host.includes(':')) return COLONS.test(host) && URL.canParse(`http://[${host}]`);
  if (NUMBERS.test(host)) {
    const parts = host.split('.');
    return parts.length === 4 && parts.every((part) => Number(part) <= 255);
  }
  return NAME.test(host);
};

/**
 * Whether these are a login, a host and a port and nothing beside: no sign a shell reads, no dash in
 * front that ssh would take for an option. For a server as a relay names it.
 */
export const isServer = ({ host, port, user }: Server): boolean =>
  typeof host === 'string' &&
  isHost(host) &&
  typeof user === 'string' &&
  LOGIN.test(user) &&
  Number.isInteger(port) &&
  port > 0 &&
  port <= 65_535;

const portOf = (text: string | undefined): number | null => {
  if (text === undefined) return PORT;
  const port = Number(text);
  return /^\d{1,5}$/.test(text) && port > 0 && port <= 65_535 ? port : null;
};

const serverOf = (
  user: string | undefined,
  host: string,
  port: string | undefined,
  name?: string,
): Server | null => {
  const number = portOf(port);
  const login = user ?? USER;
  if (number === null || !isHost(host) || !LOGIN.test(login)) return null;
  const server = { host, port: number, user: login };
  return name === undefined || name === '' || name === host ? server : { ...server, name };
};

/** `user@host:port`, `host`, `[2001:db8::1]:2222`; `port` from an option goes first. */
const readAddress = (text: string, port?: string, name?: string): Server | null => {
  const address = text.replace(/^ssh:\/\//i, '').replace(/\/$/, '');
  const at = address.lastIndexOf('@');
  const user = at < 0 ? undefined : address.slice(0, at);
  const place = address.slice(at + 1);
  const bracketed = /^\[([^\]]+)\](?::(\d+))?$/.exec(place);
  if (bracketed?.[1] !== undefined) return serverOf(user, bracketed[1], port ?? bracketed[2], name);
  // More than one colon and no brackets: an IPv6 address alone.
  if (place.split(':').length > 2) return serverOf(user, place, port, name);
  const [host = '', own] = place.split(':');
  return serverOf(user, host, port ?? own, name);
};

/** `ssh -p 2222 -i key root@host`, or `root@host name`. */
const readLine = (line: string): Server | null => {
  const words = line.split(/\s+/);
  const isCommand = words[0] === 'ssh';
  if (isCommand) words.shift();
  let port: string | undefined;
  let user: string | undefined;
  const rest: string[] = [];
  for (let at = 0; at < words.length; at += 1) {
    const word = words[at] ?? '';
    const option = /^-([a-zA-Z])(.*)$/.exec(word);
    if (option === null) rest.push(word);
    else {
      const value = option[2] === '' ? words[at + 1] : option[2];
      if (option[2] === '' && /[bcDeFiIJlLmoOpQRSwW]/.test(option[1] ?? '')) at += 1;
      if (option[1] === 'p') port = value;
      if (option[1] === 'l') user = value;
    }
  }
  const [address, ...names] = rest;
  if (address === undefined || (!isCommand && names.length > 1)) return null;
  const full = user === undefined ? address : `${user}@${address}`;
  return readAddress(full, port, isCommand ? undefined : names[0]);
};

interface Block {
  readonly alias: string;
  readonly line: string;
  host?: string;
  user?: string;
  port?: string;
}

const readConfig = (lines: readonly string[]): Servers => {
  const blocks: Block[] = [];
  for (const line of lines) {
    const [, word = '', value = ''] = CONFIG.exec(line) ?? [];
    const key = word.toLowerCase();
    const block = blocks.at(-1);
    if (key === 'host') blocks.push({ alias: value.split(/\s+/)[0] ?? '', line: line.trim() });
    else if (block === undefined) continue;
    else if (key === 'hostname') block.host = value;
    else if (key === 'user') block.user = value;
    else if (key === 'port') block.port = value;
  }
  const servers: Server[] = [];
  const wrong: string[] = [];
  for (const { alias, line, host, user, port } of blocks) {
    // `Host *` is about all of them and none.
    if (/[*?!]/.test(alias)) continue;
    const server = serverOf(user, host ?? alias, port, alias);
    if (server === null) wrong.push(line);
    else servers.push(server);
  }
  return { servers, wrong };
};

const sameAs = (server: Server) => (other: Server) =>
  other.host.toLowerCase() === server.host.toLowerCase() &&
  other.port === server.port &&
  other.user === server.user;

/** Each one once. */
export const readServers = (text: string): Servers => {
  const lines = text
    .split('\n')
    .map((line) => line.replace(/(^|\s)#.*$/, ''))
    .filter((line) => line.trim() !== '');
  const read = lines.some((line) => CONFIG_BEGINS.test(line)) ? readConfig(lines) : readList(lines);
  return {
    servers: read.servers.filter((server, at) => read.servers.findIndex(sameAs(server)) === at),
    wrong: read.wrong,
  };
};

function readList(lines: readonly string[]): Servers {
  const servers: Server[] = [];
  const wrong: string[] = [];
  for (const each of lines.flatMap((line) => line.split(/[,;]/))) {
    const line = each.trim();
    if (line === '') continue;
    const server = readLine(line);
    if (server === null) wrong.push(line);
    else servers.push(server);
  }
  return { servers, wrong };
}

/** Those that are not on the list yet. */
export const unknownOf = (
  servers: readonly Server[],
  known: readonly Server[],
): readonly Server[] => servers.filter((server) => !known.some(sameAs(server)));

/** `root@203.0.113.7`, with the port where it is another one. */
export const addressOf = ({ host, port, user }: Server): string => {
  const place = host.includes(':') && port !== PORT ? `[${host}]` : host;
  return `${user}@${place}${port === PORT ? '' : `:${port}`}`;
};
