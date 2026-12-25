// What somebody pastes to join a relay: the link its installation printed, or its address.
import { relayAddress } from '../../../shared/relay-address';
import { placeOf } from '../nav/place';

export interface JoinInput {
  /** As it was typed when it is no link: the hub reads it again. */
  readonly address: string;
  readonly password?: string;
}

/** `null` for what is neither. `localHttp`: this page may talk to a relay on the same machine. */
export const readJoin = (typed: string, localHttp: boolean): JoinInput | null => {
  const text = typed.trim();
  const hash = text.indexOf('#/join/');
  if (hash >= 0) {
    const place = placeOf(text.slice(hash));
    if (place.at !== 'join' || relayAddress(place.address, localHttp) === null) return null;
    const { address, password } = place;
    return password === undefined ? { address } : { address, password };
  }
  return relayAddress(text, localHttp) === null ? null : { address: text };
};

/** Whether plain http to this machine can work from here at all. */
export const reachesLocal = (page: Pick<Location, 'hostname'>): boolean =>
  ['localhost', '127.0.0.1', '[::1]'].includes(page.hostname);
