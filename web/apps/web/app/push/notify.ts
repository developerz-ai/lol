// `POST /api/notify`: a relay tells its owner something. It proves whose relay it is with the token
// the page gave it, so it can reach that one person and nobody else, and only until they take it
// off their list.
import { t } from '@ultimat3/action';
import { type Actor, userActor, withChildContext } from '@ultimat3/core';
import type { Route, UltimateRequest } from '@ultimat3/http';
import { pushToActor } from '@ultimat3/pwa';
import { NOTICE_AGAIN, NOTICE_TITLE_MOST } from '@web/protocol';
// For its effect: the message's text goes through the catalog, whichever page was opened before.
import '@web/i18n';
import { MEMBER } from '../../shared/roles';
import { hubKeys } from '../keys/hub-keys';
import { hubOrigin } from '../origin';
import { readNotify } from '../relays/access';
import { relayById } from '../relays/repo';

const Notice = t.object({
  title: t.string.min(1).max(NOTICE_TITLE_MOST),
  body: t.string.max(400),
  /** The relay's id of the session it is about. That of somebody's own tmux holds its whole name. */
  session: t.optional(t.string.min(1).max(200)),
});

/** A person's own allowance, shared by all their relays: ten at once, then one in six seconds. */
const BUCKET = { capacity: 10, refillPerSecond: 1 / 6 } as const;

const bearerOf = (request: UltimateRequest): string | null =>
  /^Bearer ([A-Za-z0-9_.-]+)$/i.exec(request.header('authorization') ?? '')?.[1] ?? null;

interface Sender {
  readonly owner: Actor;
  /** This hub's id of the relay that sends. */
  readonly relay: string;
}

/** Whose relay the token speaks for, or `null`: not ours, too old, or off its owner's list. */
async function senderOf(request: UltimateRequest, now: Date): Promise<Sender | null> {
  const token = bearerOf(request);
  if (token === null) return null;
  const claims = await readNotify(await hubKeys(), hubOrigin, token, now);
  if (claims === null) return null;
  const { user, person, relay } = claims;
  const owner = userActor({ id: user, orgId: person, roles: [MEMBER] });
  const listed = await withChildContext({ actor: owner }, () => relayById(person, relay));
  return listed === null ? null : { owner, relay };
}

/** What `authenticate` found out, for the handler of the same request. */
const senders = new WeakMap<Request, Sender>();

/** The relay does not know its id here, so it cannot say where a tap leads: this can. */
export const linkTo = (relay: string, session: string | undefined): string =>
  session === undefined
    ? '/deck'
    : `/deck#/session/${encodeURIComponent(relay)}/${encodeURIComponent(session)}`;

export const notifyRoute: Route = {
  method: 'POST',
  path: '/api/notify',
  meta: {
    name: 'push.notify',
    auth: 'required',
    // The one route a session's cookie means nothing to.
    async authenticate(request, ctx) {
      const sender = await senderOf(request, ctx.now());
      if (sender === null) return null;
      senders.set(request.raw, sender);
      return sender.owner;
    },
    csrf: 'cookieless',
    rateLimit: 'notify',
    rateLimitBucket: BUCKET,
  },
  async handler(request, ctx) {
    const relay = senders.get(request.raw)?.relay ?? '';
    const { title, body, session } = await request.body(Notice);
    const report = await pushToActor(ctx.actor.id, {
      titleKey: 'hub.push.title',
      bodyKey: 'hub.push.body',
      params: { title, body },
      url: linkTo(relay, session),
      tag: `${relay}/${session ?? ''}`,
      // Sent again it takes the place of the first: one device that cannot be reached would else
      // ring all the others three times.
      renotify: (request.header(NOTICE_AGAIN) ?? '') === '',
    });
    return Response.json({ devices: report.delivered });
  },
};
