import { defineError } from '@ultimat3/core/page';

export const RelayAddressError = defineError({
  code: 'X_LOL_HUB_ADDRESS',
  title: 'this cannot be the address of a relay',
  status: 422,
  cause: () => 'a relay is reached over https, at a host name with nothing after it',
  fix: () => "relayAdd({ address: 'https://relay.example.com' })",
});

export const RelayUnknownError = defineError({
  code: 'X_LOL_HUB_RELAY_UNKNOWN',
  title: 'this relay is not on your list',
  status: 404,
  cause: () => 'no relay of the signed-in person has this id',
  fix: () => 'deckStart({})   // answers the list, with the id of each',
});

export const RelaysFullError = defineError<{ readonly max: number }>({
  code: 'X_LOL_HUB_RELAYS_FULL',
  title: 'your list of relays is full',
  status: 409,
  cause: ({ max }) => `one person keeps at most ${max} relays`,
  fix: () => 'relayRemove({ id })   // one you no longer use',
});
