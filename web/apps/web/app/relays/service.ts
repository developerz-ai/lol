// The rules of a person's list of relays.
import { URL_MAX } from '@web/db';
import { relayAddress, relayName } from '../../shared/relay-address';
import { RelayAddressError, RelaysFullError, RelayUnknownError } from './errors';
import {
  deleteRelay,
  insertRelay,
  inTurn,
  placeRelays,
  RELAYS_MAX,
  type Relay,
  relayAt,
  relayById,
  relaysOf,
  renameRelay,
} from './repo';

export interface AddRelay {
  readonly personId: string;
  readonly typed: string;
  readonly name: string | undefined;
  /** Whether `http://localhost` is a relay here: development. */
  readonly localHttp: boolean;
}

/** Adding one that is there already answers it, so opening a join link twice is no error. */
export async function addRelay(input: AddRelay): Promise<Relay> {
  const address = relayAddress(input.typed, input.localHttp);
  if (address === null || address.length > URL_MAX) throw new RelayAddressError();
  return await inTurn(() => addTo(input, address));
}

async function addTo({ personId, name }: AddRelay, address: string): Promise<Relay> {
  const known = await relaysOf(personId);
  const same = known.find((relay) => relay.address === address);
  if (same !== undefined) return same;
  if (known.length >= RELAYS_MAX) throw new RelaysFullError({ max: RELAYS_MAX });
  const last = known.at(-1);
  await insertRelay({
    personId,
    address,
    name: name ?? relayName(address).slice(0, 60),
    position: last === undefined ? 0 : last.position + 1,
  });
  const added = await relayAt(personId, address);
  if (added === null) throw new RelayUnknownError();
  return added;
}

export async function theRelay(personId: string, id: string): Promise<Relay> {
  const relay = await relayById(personId, id);
  if (relay === null) throw new RelayUnknownError();
  return relay;
}

export async function nameRelay(id: string, name: string): Promise<Relay> {
  const relay = await renameRelay(id, name);
  if (relay === null) throw new RelayUnknownError();
  return relay;
}

/** Removing one that is gone is what was asked for. */
export async function removeRelay(personId: string, id: string): Promise<void> {
  await deleteRelay(personId, id);
}

/** The ids in their new order. One that is not theirs changes nothing; one left out goes last. */
export async function orderRelays(personId: string, ids: readonly string[]): Promise<void> {
  const known = (await relaysOf(personId)).map(({ id }) => id);
  const named = [...new Set(ids)].filter((id) => known.includes(id));
  await placeRelays([...named, ...known.filter((id) => !named.includes(id))]);
}
