// A relay's message to its owner's devices, through the real pipeline, database and encryption.
// Only the push service is made up: it takes what a browser would be handed, and opens it.
import { type Actor, ctxOf, runWithContext } from '@ultimat3/core';
import { dbExecutor } from '@ultimat3/db';
import {
  DEV_VAPID_KEYS,
  decryptPushMessage,
  installWebPush,
  postgresPushSubscriptionStore,
} from '@ultimat3/pwa';
import { afterAll, beforeAll, expect, unitTest } from '@ultimat3/testing';
import { api } from '../../api';
import { useDatabase } from '../../test/database';
import { githubPerson, signedIn } from '../../test/people';
import { send } from '../../test/pipeline';
import { linkTo, notifyRoute } from './notify';

useDatabase();

/** What each endpoint received, and which of them the push service says are gone. */
const received = new Map<string, Uint8Array<ArrayBuffer>[]>();
const gone = new Set<string>();
let release = (): void => undefined;

beforeAll(async () => {
  release = await installWebPush({
    store: postgresPushSubscriptionStore({ executor: dbExecutor() }),
    keys: DEV_VAPID_KEYS,
    subject: 'https://hub.example.com',
    fetch: (async (url: string | URL | Request, init?: RequestInit) => {
      const endpoint = String(url);
      if (gone.has(endpoint)) return new Response(null, { status: 410 });
      const body = new Uint8Array(await new Response(init?.body).arrayBuffer());
      received.set(endpoint, [...(received.get(endpoint) ?? []), body]);
      return new Response(null, { status: 201 });
    }) as typeof fetch,
  });
});
afterAll(() => release());

let last = 5000;
const person = (): Promise<Actor> => {
  last += 1;
  return signedIn(githubPerson(last, `p${last}`));
};

/** A browser that said yes: its endpoint, and the keys only it has. */
async function device(actor: Actor) {
  const pair = await crypto.subtle.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, [
    'deriveBits',
  ]);
  const publicKey = new Uint8Array(await crypto.subtle.exportKey('raw', pair.publicKey));
  const authSecret = crypto.getRandomValues(new Uint8Array(16));
  const endpoint = `https://fcm.googleapis.com/fcm/send/${crypto.randomUUID()}`;
  await api.actions.pushOn.as(actor, {
    endpoint,
    expirationTime: null,
    keys: {
      p256dh: Buffer.from(publicKey).toString('base64url'),
      auth: Buffer.from(authSecret).toString('base64url'),
    },
    locale: 'en',
    timeZone: 'Europe/Berlin',
  });
  const shown = async (): Promise<unknown[]> =>
    await Promise.all(
      (received.get(endpoint) ?? []).map(async (body) => {
        const keys = { privateKey: pair.privateKey, publicKey, authSecret };
        return JSON.parse(new TextDecoder().decode(await decryptPushMessage(body, keys)));
      }),
    );
  return { endpoint, shown };
}

const request = send([notifyRoute]);
const notify = (token: string | null, body: unknown): Promise<Response> =>
  request('/api/notify', {
    method: 'POST',
    headers: {
      'content-type': 'application/json',
      ...(token === null ? {} : { authorization: `Bearer ${token}` }),
    },
    body: JSON.stringify(body),
  });

const relayOf = async (actor: Actor) =>
  await api.actions.relayAdd.as(actor, { address: 'https://relay.example.com' });

const NOTICE = { title: 'acme/shop: a question for you', body: 'box-1', session: 's 1' };

unitTest('no token, a wrong one, and the one for the relay itself reach nobody', async () => {
  const ada = await person();
  const phone = await device(ada);
  const { access } = await relayOf(ada);
  for (const token of [null, 'nonsense', access.token, `${access.notify}x`]) {
    expect((await notify(token, NOTICE)).status).toBe(401);
  }
  expect(await phone.shown()).toEqual([]);
});

unitTest(
  'a relay taken off the list is silent at once, and so is one of a deleted account',
  async () => {
    const [ada, bob] = [await person(), await person()];
    const phone = await device(ada);
    const [mine, his] = [await relayOf(ada), await relayOf(bob)];
    await api.actions.relayRemove.as(ada, { id: mine.relay.id });
    expect((await notify(mine.access.notify, NOTICE)).status).toBe(401);
    await api.actions.accountDelete.as(bob, {});
    expect((await notify(his.access.notify, NOTICE)).status).toBe(401);
    expect(await phone.shown()).toEqual([]);
  },
);

unitTest('a message that says nothing, or too much, is refused', async () => {
  const { access } = await relayOf(await person());
  for (const body of [{}, { ...NOTICE, title: '' }, { ...NOTICE, body: 'x'.repeat(401) }, 'text']) {
    expect((await notify(access.notify, body)).status).toBe(422);
  }
});

unitTest('every device of the owner shows it, and nobody else’s', async () => {
  const [ada, eve] = [await person(), await person()];
  const [phone, laptop, other] = [await device(ada), await device(ada), await device(eve)];
  const { relay, access } = await relayOf(ada);
  const answer = await notify(access.notify, NOTICE);
  expect(answer.status).toBe(200);
  expect(await answer.json()).toEqual({ devices: 2 });
  for (const { shown } of [phone, laptop]) {
    expect(await shown()).toMatchObject([
      {
        title: NOTICE.title,
        body: NOTICE.body,
        url: `/deck#/session/${relay.id}/s%201`,
        tag: `${relay.id}/s 1`,
      },
    ]);
  }
  expect(await other.shown()).toEqual([]);
});

unitTest('a device that is gone is forgotten, one that was switched off too', async () => {
  const ada = await person();
  const [phone, laptop] = [await device(ada), await device(ada)];
  const { access } = await relayOf(ada);
  gone.add(phone.endpoint);
  expect(await (await notify(access.notify, NOTICE)).json()).toEqual({ devices: 1 });
  gone.delete(phone.endpoint);
  expect(await (await notify(access.notify, NOTICE)).json()).toEqual({ devices: 1 });
  await api.actions.pushOff.as(ada, { endpoint: laptop.endpoint });
  expect(await (await notify(access.notify, NOTICE)).json()).toEqual({ devices: 0 });
});

unitTest('one person’s relays share one allowance; another person has their own', async () => {
  const [ada, bob] = [await person(), await person()];
  const first = await relayOf(ada);
  const second = await api.actions.relayAdd.as(ada, { address: 'https://two.example.com' });
  const his = await relayOf(bob);
  const statuses: number[] = [];
  for (let n = 0; n < 11; n += 1) {
    const { notify: token } = (n % 2 === 0 ? first : second).access;
    const answer = await notify(token, NOTICE);
    statuses.push(answer.status);
    if (answer.status === 429) expect(Number(answer.headers.get('retry-after'))).toBeGreaterThan(0);
  }
  expect(statuses).toEqual([...Array(10).fill(200), 429]);
  expect((await notify(his.access.notify, NOTICE)).status).toBe(200);
});

unitTest('a tap leads to the deck of this hub, whatever the relay calls its session', () => {
  expect(linkTo('r', undefined)).toBe('/deck');
  expect(linkTo('r', '../../evil?x=//evil.example.com')).toBe(
    '/deck#/session/r/..%2F..%2Fevil%3Fx%3D%2F%2Fevil.example.com',
  );
  expect(runWithContext(ctxOf({}), () => linkTo('r', 's'))).toBe('/deck#/session/r/s');
});
