// The host a relay answers at, and that it stays the same: members have it in their list.
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import type { Config } from '../config';
import type { Fetch } from '../providers/models';
import { namesFor, publicAddress } from './names';

const fileOf = (data: string): string => join(data, 'host');

const remembered = (data: string): string | null => {
  try {
    return readFileSync(fileOf(data), 'utf8').trim() || null;
  } catch {
    return null; // the first start, or one that never got a certificate
  }
};

export const remember = (data: string, host: string): void => {
  writeFileSync(fileOf(data), `${host}\n`);
};

/** One when it is settled, else the names to try, best first. */
export const hostsFor = async (
  { origin, data }: Pick<Config, 'origin' | 'data'>,
  get: Fetch,
): Promise<readonly string[]> => {
  if (origin !== null) return [new URL(origin).hostname];
  const kept = remembered(data);
  let address: string;
  try {
    address = await publicAddress(get);
  } catch (thrown) {
    if (kept !== null) return [kept]; // nobody to ask today: it is where it was
    throw thrown;
  }
  const names = namesFor(address);
  // Kept while the machine has the same address, though another name would be tried first today.
  return kept !== null && names.includes(kept) ? [kept] : names;
};
