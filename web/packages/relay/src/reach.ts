// Which addresses the relay connects to. A member types them, so the relay must not become a way
// into the machine or the network it runs in.
import { lookup } from 'node:dns/promises';
import { BlockList, isIP, isIPv6 } from 'node:net';
import { refuse } from './problem';

/** The address to connect to; throws when the relay does not go there. */
export type Dial = (host: string) => Promise<string>;

export type Lookup = (host: string) => Promise<readonly string[]>;

const never = new BlockList();
for (const [net, bits] of [
  ['0.0.0.0', 8],
  ['127.0.0.0', 8],
  ['169.254.0.0', 16],
  ['224.0.0.0', 4],
  ['240.0.0.0', 4],
] as const) {
  never.addSubnet(net, bits, 'ipv4');
}
never.addAddress('::', 'ipv6');
never.addAddress('::1', 'ipv6');
never.addSubnet('fe80::', 10, 'ipv6');
never.addSubnet('ff00::', 8, 'ipv6');

const lan = new BlockList();
for (const [net, bits] of [
  ['10.0.0.0', 8],
  ['172.16.0.0', 12],
  ['192.168.0.0', 16],
  ['100.64.0.0', 10],
] as const) {
  lan.addSubnet(net, bits, 'ipv4');
}
lan.addSubnet('fc00::', 7, 'ipv6');

/** The IPv4 address inside an IPv6 one (`::ffff:a.b.c.d`, NAT64, 6to4), which is where it leads. */
const embedded = (address: string): string | null => {
  const groups = expand(address);
  const v4 = (high: number, low: number) => [high >> 8, high & 255, low >> 8, low & 255].join('.');
  const [a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, g = 0, h = 0] = groups;
  const zeros = c === 0 && d === 0 && e === 0;
  if (a === 0 && b === 0 && zeros && f === 0xffff) return v4(g, h);
  if (a === 0 && b === 0 && zeros && f === 0 && g !== 0) return v4(g, h);
  if (a === 0x64 && b === 0xff9b && zeros && f === 0) return v4(g, h);
  if (a === 0x2002) return v4(b, c);
  return null;
};

const expand = (address: string): readonly number[] => {
  const plain = address.replace(/%.*$/, '').replace(/(\d+)\.(\d+)\.(\d+)\.(\d+)$/, (_, ...p) => {
    const [w, x, y, z] = p.slice(0, 4).map(Number) as [number, number, number, number];
    return `${((w << 8) | x).toString(16)}:${((y << 8) | z).toString(16)}`;
  });
  const [left = '', right] = plain.split('::');
  const groups = (part: string) => (part === '' ? [] : part.split(':').map((g) => parseInt(g, 16)));
  const start = groups(left);
  if (right === undefined) return start;
  const end = groups(right);
  return [...start, ...Array<number>(8 - start.length - end.length).fill(0), ...end];
};

/** Whose an address is, as far as it says: anybody with IPv6 has the 2^64 of a /64 for themselves. */
export const networkOf = (address: string): string => {
  if (!isIPv6(address)) return address;
  const groups = expand(address).slice(0, 4);
  return embedded(address) ?? `${groups.map((group) => group.toString(16)).join(':')}::/64`;
};

export type Where = 'public' | 'lan' | 'never';

export const whereIs = (address: string): Where => {
  const inner = isIPv6(address) ? embedded(address) : null;
  if (inner !== null) return whereIs(inner);
  const family = isIPv6(address) ? 'ipv6' : 'ipv4';
  if (never.check(address, family)) return 'never';
  return lan.check(address, family) ? 'lan' : 'public';
};

const lookupAll: Lookup = async (host) => (await lookup(host, { all: true })).map((a) => a.address);

export const dialWith = (allowLan: boolean, resolve: Lookup = lookupAll): Dial => {
  return async (typed) => {
    const host = typed.replace(/^\[(.*)\]$/, '$1');
    let found: readonly string[];
    try {
      found = isIP(host) === 0 ? await resolve(host) : [host];
    } catch {
      throw refuse('no_such_host', `There is no server called ${host}.`, 'Check the address.');
    }
    // One bad address is enough: a name that leads to two places may be asked again and lead to it.
    for (const address of found) {
      const where = whereIs(address);
      if (where === 'never') {
        throw refuse(
          'not_reachable',
          `${host} is an address of the relay itself, not of a server.`,
          'Use the public address of the server.',
        );
      }
      if (where === 'lan' && !allowLan) {
        throw refuse(
          'not_reachable',
          `${host} is on a private network, and this relay does not go there.`,
          'Use the public address of the server, or a relay of your own.',
        );
      }
    }
    // Containers often have no IPv6, so an IPv4 address goes first.
    const best = found.find((address) => isIP(address) === 4) ?? found[0];
    if (best === undefined) {
      throw refuse('no_such_host', `There is no server called ${host}.`, 'Check the address.');
    }
    return best;
  };
};
