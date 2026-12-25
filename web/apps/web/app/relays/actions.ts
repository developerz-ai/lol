// What the deck asks this hub: who am I, which relays are mine, and a token for one of them.
import { action, t } from '@ultimat3/action';
import type { Ctx } from '@ultimat3/core';
import { can } from '@ultimat3/policy';
import { RELAY_NAME_MAX, URL_MAX } from '@web/db';
import { USE_DECK } from '../../shared/roles';
import { theAccount } from '../auth/account';
import { renewCookies } from '../auth/cookie';
import { hubKeys } from '../keys/hub-keys';
import { hubOrigin, isDevelopment } from '../origin';
import { type Access, accessTo, uidOf } from './access';
import { RELAYS_MAX, type Relay, relaysOf } from './repo';
import { addRelay, nameRelay, orderRelays, removeRelay, theRelay } from './service';

const policy = can(USE_DECK);

const RelayView = t.object({ id: t.uuid, name: t.string, address: t.string });
const AccessView = t.object({ token: t.string, expiresAt: t.number, notify: t.string });
const Done = t.object({ ok: t.boolean });
const Name = t.string.min(1).max(RELAY_NAME_MAX);

const viewOf = ({ id, name, address }: Relay) => ({ id, name, address });

/** A minute's worth for a person with many relays and tabs, and an end to a loop. */
const OFTEN = { limit: 240, windowMs: 60_000 } as const;
const SELDOM = { limit: 60, windowMs: 60_000 } as const;

async function accessFor(ctx: Ctx, relay: Relay): Promise<Access> {
  const [holder, keys] = await Promise.all([theAccount(ctx), hubKeys()]);
  return await accessTo({ keys, origin: hubOrigin, holder, relay, now: ctx.now() });
}

/**
 * The first thing the deck asks. Also what keeps the session's cookie from running out. Each relay
 * comes with its token: a first visit would ask for it next, one more trip before it sees anything.
 */
export const deckStart = action({
  input: t.object({}),
  output: t.object({
    me: t.object({
      uid: t.string,
      login: t.string,
      name: t.string,
      avatar: t.nullable(t.string),
    }),
    relays: t.array(
      t.object({ id: t.uuid, name: t.string, address: t.string, access: AccessView }),
    ),
  }),
  policy,
  rateLimit: SELDOM,
  errors: ['X_LOL_ACCOUNT_GONE'],
  async handle({ ctx }) {
    const me = await theAccount(ctx);
    const { githubId, login, name, avatar } = me;
    renewCookies(uidOf(githubId));
    const [relays, keys] = await Promise.all([relaysOf(me.personId), hubKeys()]);
    const mine = { keys, origin: hubOrigin, holder: me, now: ctx.now() };
    return {
      me: { uid: uidOf(githubId), login, name, avatar },
      relays: await Promise.all(
        relays.map(async (relay) => ({
          ...viewOf(relay),
          access: await accessTo({ ...mine, relay }),
        })),
      ),
    };
  },
});

export const relayToken = action({
  input: t.object({ relay: t.uuid }),
  output: AccessView,
  policy,
  rateLimit: OFTEN,
  errors: ['X_LOL_ACCOUNT_GONE', 'X_LOL_HUB_RELAY_UNKNOWN'],
  handle: async ({ input, ctx }) =>
    await accessFor(ctx, await theRelay(ctx.actor.orgId ?? '', input.relay)),
});

export const relayAdd = action({
  input: t.object({
    address: t.string.min(1).max(URL_MAX),
    name: t.optional(Name),
  }),
  output: t.object({ relay: RelayView, access: AccessView }),
  policy,
  rateLimit: SELDOM,
  errors: [
    'X_LOL_ACCOUNT_GONE',
    'X_LOL_HUB_ADDRESS',
    'X_LOL_HUB_RELAY_UNKNOWN',
    'X_LOL_HUB_RELAYS_FULL',
  ],
  async handle({ input, ctx }) {
    const relay = await addRelay({
      personId: ctx.actor.orgId ?? '',
      typed: input.address,
      name: input.name,
      localHttp: isDevelopment(),
    });
    return { relay: viewOf(relay), access: await accessFor(ctx, relay) };
  },
});

export const relayRename = action({
  input: t.object({ id: t.uuid, name: Name }),
  output: RelayView,
  policy,
  rateLimit: SELDOM,
  errors: ['X_LOL_HUB_RELAY_UNKNOWN'],
  handle: async ({ input }) => viewOf(await nameRelay(input.id, input.name)),
});

export const relayRemove = action({
  input: t.object({ id: t.uuid }),
  output: Done,
  policy,
  rateLimit: SELDOM,
  async handle({ input, ctx }) {
    await removeRelay(ctx.actor.orgId ?? '', input.id);
    return { ok: true };
  },
});

export const relayOrder = action({
  input: t.object({ ids: t.array(t.uuid, { max: RELAYS_MAX }) }),
  output: Done,
  policy,
  rateLimit: SELDOM,
  async handle({ input, ctx }) {
    await orderRelays(ctx.actor.orgId ?? '', input.ids);
    return { ok: true };
  },
});
