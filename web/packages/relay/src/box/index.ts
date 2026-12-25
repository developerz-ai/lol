// What the relay gets of a box: see port.ts.
import { Host } from './host';
import { makeKey, readKey } from './keys';
import type { Ssh } from './port';

export const ssh: Ssh = {
  host: (env, events) => new Host(env, events),
  makeKey,
  readKey,
};
