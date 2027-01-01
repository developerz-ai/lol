// What the deck asks, as signed-in people, over a real database. The refusals first.
import { type Actor, ctxOf, runWithContext } from '@ultimat3/core';
import { db, sql } from '@ultimat3/db';
import { expect, unitTest } from '@ultimat3/testing';
import { api } from '../../api';
import { useDatabase } from '../../test/database';
import { githubPerson, signedIn } from '../../test/people';
import { hubKeys } from '../keys/hub-keys';
import { verifyJwt } from '../keys/jwt';
import { hubOrigin } from '../origin';
import { readNotify } from './access';
import { RELAYS_MAX } from './repo';

useDatabase();

const { deckStart, relayAdd, relayOrder, relayRemove, relayRename, relayToken } = api.actions;

let last = 1000;
const person = (login: string): Promise<Actor> => {
  last += 1;
  return signedIn(githubPerson(last, login));
};

const refusal = (work: Promise<unknown>): Promise<unknown> =>
  work.then(
    () => 'no refusal',
    (error: unknown) => error,
  );

const namesOf = async (actor: Actor): Promise<readonly string[]> =>
  (await deckStart.as(actor, {})).relays.map(({ name }) => name);

unitTest('nobody signed in gets nothing', async () => {
  const calls = [
    deckStart.as(null, {}),
    relayAdd.as(null, { address: 'relay.example.com' }),
    relayToken.as(null, { relay: crypto.randomUUID() }),
  ];
  for (const call of calls) expect(await refusal(call)).toBeUltimateError('X_UNAUTHENTICATED');
});

unitTest('one person cannot see, use, rename or remove the relay of another', async () => {
  const [ada, eve] = await Promise.all([person('ada'), person('eve')]);
  const { relay } = await relayAdd.as(ada, { address: 'https://ada.example.com' });
  expect(await namesOf(eve)).toEqual([]);
  for (const call of [
    relayToken.as(eve, { relay: relay.id }),
    relayRename.as(eve, { id: relay.id, name: 'mine now' }),
  ]) {
    expect(await refusal(call)).toBeUltimateError('X_LOL_HUB_RELAY_UNKNOWN');
  }
  await relayRemove.as(eve, { id: relay.id });
  await relayOrder.as(eve, { ids: [relay.id] });
  expect(await namesOf(ada)).toEqual(['ada.example.com']);
});

unitTest('what is no relay address is refused', async () => {
  const ada = await person('ada');
  for (const address of ['http://relay.example.com', 'http://localhost:4100', 'nonsense here']) {
    expect(await refusal(relayAdd.as(ada, { address }))).toBeUltimateError('X_LOL_HUB_ADDRESS');
  }
});

unitTest('a list has an end', async () => {
  const ada = await person('ada');
  for (let n = 0; n < RELAYS_MAX; n += 1) {
    await relayAdd.as(ada, { address: `r${n}.example.com` });
  }
  const more = relayAdd.as(ada, { address: 'more.example.com' });
  expect(await refusal(more)).toBeUltimateError('X_LOL_HUB_RELAYS_FULL');
  // One that is there already is still no error.
  await relayAdd.as(ada, { address: 'r0.example.com' });
});

unitTest('the end of a list holds when all are added at once, and each has its place', async () => {
  const ada = await person('ada');
  const all = await Promise.allSettled(
    Array.from({ length: RELAYS_MAX + 10 }, (_, n) =>
      relayAdd.as(ada, { address: `r${n}.example.com` }),
    ),
  );
  expect(all.filter(({ status }) => status === 'fulfilled')).toHaveLength(RELAYS_MAX);
  const places = await db().query<{ position: number }>(sql`
    select position from relays where person_id = ${ada.orgId ?? ''}::uuid order by position`);
  expect(places.map(({ position }) => position)).toEqual([...Array(RELAYS_MAX).keys()]);
});

unitTest('the same address twice is one relay, also when two tabs add it at once', async () => {
  const ada = await person('ada');
  const [one, two] = await Promise.all([
    relayAdd.as(ada, { address: 'https://relay.example.com', name: 'Work' }),
    relayAdd.as(ada, { address: 'relay.example.com/' }),
  ]);
  expect(one.relay.id).toBe(two.relay.id);
  expect((await deckStart.as(ada, {})).relays).toHaveLength(1);
  // The same relay on two people's lists is two rows: a team shares one.
  const bob = await person('bob');
  const his = await relayAdd.as(bob, { address: 'relay.example.com' });
  expect(his.relay.id).not.toBe(one.relay.id);
});

unitTest('the deck is told who one is, and the relays in their order', async () => {
  const ada = await person('ada');
  const ids: string[] = [];
  for (const name of ['a', 'b', 'c']) {
    ids.push((await relayAdd.as(ada, { address: `${name}.example.com`, name })).relay.id);
  }
  const [a = '', , c = ''] = ids;
  await relayOrder.as(ada, { ids: [c, crypto.randomUUID(), a] });
  expect(await namesOf(ada)).toEqual(['c', 'a', 'b']);
  await relayRename.as(ada, { id: c, name: 'first' });
  await relayRemove.as(ada, { id: a });
  expect(await namesOf(ada)).toEqual(['first', 'b']);
  const { me } = await deckStart.as(ada, {});
  expect(me).toEqual({
    uid: `gh:${last}`,
    login: 'ada',
    name: 'ada of tests',
    avatar: `https://avatars.example.com/${last}`,
  });
});

unitTest(
  'each relay of the list comes with its own token, so nobody asks a second time',
  async () => {
    const ada = await person('ada');
    for (const name of ['a', 'b']) await relayAdd.as(ada, { address: `${name}.example.com` });
    const { relays } = await deckStart.as(ada, {});
    const keys = await hubKeys();
    for (const { address, access } of relays) {
      const nowMs = access.expiresAt - 30 * 60 * 1000;
      const claims = await verifyJwt(keys, access.token, { iss: hubOrigin, aud: address, nowMs });
      expect(claims).toMatchObject({ aud: address, sub: `gh:${last}` });
    }
    expect(new Set(relays.map(({ access }) => access.token)).size).toBe(2);
  },
);

unitTest('a token is for one relay and one hour, and opens nothing at the hub', async () => {
  const ada = await person('ada');
  const { relay, access } = await relayAdd.as(ada, { address: 'https://relay.example.com' });
  const keys = await hubKeys();
  const now = access.expiresAt - 30 * 60 * 1000;
  const claims = await verifyJwt(keys, access.token, {
    iss: hubOrigin,
    aud: 'https://relay.example.com',
    nowMs: now,
  });
  expect(claims).toEqual({
    iss: hubOrigin,
    aud: 'https://relay.example.com',
    sub: `gh:${last}`,
    login: 'ada',
    name: 'ada of tests',
    avatar: `https://avatars.example.com/${last}`,
    iat: access.expiresAt / 1000 - 3600,
    exp: access.expiresAt / 1000,
  });
  expect(await readNotify(keys, hubOrigin, access.token, new Date(now))).toBeNull();
  const again = await relayToken.as(ada, { relay: relay.id });
  expect((await readNotify(keys, hubOrigin, again.notify, new Date(now)))?.relay).toBe(relay.id);
});

unitTest('the notify token opens nothing on the relay', async () => {
  const ada = await person('ada');
  const { access } = await relayAdd.as(ada, { address: 'https://relay.example.com' });
  const asRelay = { iss: hubOrigin, aud: 'https://relay.example.com', nowMs: Date.now() };
  expect(await verifyJwt(await hubKeys(), access.notify, asRelay)).toBeNull();
});

unitTest('an account that was deleted a moment ago is signed out', async () => {
  const ada = await person('ada');
  await relayAdd.as(ada, { address: 'relay.example.com' });
  await runWithContext(ctxOf({ actor: ada }), () => api.actions.accountDelete.as(ada, {}));
  expect(await refusal(deckStart.as(ada, {}))).toBeUltimateError('X_LOL_ACCOUNT_GONE');
});
