// This process's keys: read once, on first use.
import { env } from '../../../../app.config';
import { isLocal } from '../origin';
import { type HubKeys, readKeys } from './signing';

let keys: Promise<HubKeys> | undefined;

export const hubKeys = (): Promise<HubKeys> => {
  keys ??= readKeys(env, isLocal());
  return keys;
};
