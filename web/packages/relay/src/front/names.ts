// Which names a relay can have when nobody gave it one, and what its certificate asks for.
import { isIPv4 } from 'node:net';
import { defineError } from '@ultimat3/core/page';
import { readBounded } from '../bounded';
import type { Fetch } from '../providers/models';

const NoAddress = defineError({
  code: 'X_LOL_RELAY_ADDRESS',
  title: 'the relay does not know its public address',
  offSocket: true,
  cause: 'nobody could say the public IPv4 address of this machine',
  fix: 'docker run -e RELAY_HOST=relay.example.com …   # a name that leads to this machine',
});

const WHO_AM_I = ['https://checkip.amazonaws.com', 'https://api.ipify.org'];

export const publicAddress = async (get: Fetch): Promise<string> => {
  for (const url of WHO_AM_I) {
    try {
      const response = await get(url, { signal: AbortSignal.timeout(10_000), redirect: 'error' });
      const address = (await readBounded(response, 256)).trim();
      if (response.ok && isIPv4(address)) return address;
    } catch {
      // The next one is asked; when none answers it is said below.
    }
  }
  throw new NoAddress();
};

/**
 * Best first. `sslip.io` and `nip.io` answer any name that holds an address with that address.
 * Each is one domain for everybody: Let's Encrypt gives both far more than the usual 50
 * certificates a week, but the number can be used up. The bare address shares its limit with
 * nobody; its certificate lasts six days, so a relay that was off for a week gets a new one first.
 */
export const namesFor = (address: string): readonly string[] => {
  const word = address.replaceAll('.', '-');
  return [`${word}.sslip.io`, `${word}.nip.io`, address];
};
