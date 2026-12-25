// What `x exercise` cannot guess about this app: an input that has to name a real row, and what
// reads nothing on purpose. `x exercise --json` prints the entry to paste for each action it could
// not reach. A contract test reads the same entries: `target.contract({ exercise })`.
import { useContext } from '@ultimat3/core';
import { defineExercise } from '@ultimat3/testing';
import { db } from '@web/db';
import { insertRelay, relayAt } from './app/relays/repo';

/**
 * The row of whoever calls, written again if it is gone: the pass also runs `accountDelete`, in any
 * order, as the same people.
 */
async function aPerson(): Promise<string> {
  const id = useContext().actor.orgId ?? '';
  const row = { id, githubId: id.replaceAll('-', '').slice(0, 20), login: 'ada', name: 'Ada' };
  await db.people.upsertAll([{ ...row, avatar: null }], {
    onConflict: ['id'],
    onMatch: 'nothing',
  });
  return id;
}

/** A relay of whoever calls. */
async function aRelay(): Promise<string> {
  const personId = await aPerson();
  const address = 'https://exercise.example.com';
  await insertRelay({ personId, address, name: 'exercise', position: 0 });
  return (await relayAt(personId, address))?.id ?? '';
}

/** What a browser hands over when somebody switches messages on; the keys are made up. */
const subscription = () => ({
  // Each call from a browser of its own: one browser belongs to one person.
  endpoint: `https://fcm.googleapis.com/fcm/send/${crypto.randomUUID()}`,
  expirationTime: null,
  keys: {
    p256dh:
      'BEl62iUYgUivxIkv69yViEuiBIa-Ib9-SkvMeAtA3LFgDzkrxZJjSgSnfckjBJuBkr3qBUYIHBQFLXYp5Nksh8U',
    auth: 'AAAAAAAAAAAAAAAAAAAAAA',
  },
  locale: 'en',
  timeZone: 'Europe/Berlin',
});

export const exercise = defineExercise(
  {
    health: { empty: 'answers that the process is up, and reads nothing' },
    pushOn: { input: subscription },
    deckStart: {
      input: async () => {
        await aPerson();
        return {};
      },
    },
    relayAdd: {
      input: async () => {
        await aPerson();
        return { address: 'https://relay.example.com' };
      },
    },
    relayRename: { input: async (drawn) => ({ ...drawn, id: await aRelay() }) },
    relayToken: { input: async () => ({ relay: await aRelay() }) },
  },
  { routes: { '/sign-in': { empty: 'reads the reason out of its own address, nothing else' } } },
);
