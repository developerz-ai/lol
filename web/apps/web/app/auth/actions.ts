import { action, t } from '@ultimat3/action';
import { revokeOtherSessions, signOutHeaders } from '@ultimat3/auth';
import { hasRequest, useRequestContext } from '@ultimat3/http';
import { can } from '@ultimat3/policy';
import { USE_DECK } from '../../shared/roles';
import { appAuth } from './auth';
import { nobodyCookie } from './cookie';
import { deleteAccount } from './service';

/**
 * Signs out every other browser of the person, for somebody who lost one. Their push messages end
 * with it. This one stays in, so nothing is asked before and no cookie goes.
 */
export const sessionsEnd = action({
  input: t.object({}),
  output: t.object({ ok: t.boolean }),
  policy: can(USE_DECK),
  async handle({ ctx }) {
    // Without a session of its own there is none to spare.
    await revokeOtherSessions(appAuth().sessions, ctx.actor.id, ctx.actor.sessionId ?? '');
    return { ok: true };
  },
});

/** Deletes everything this hub knows of the person. Their relays keep theirs until they leave them. */
export const accountDelete = action({
  input: t.object({}),
  output: t.object({ ok: t.boolean }),
  policy: can(USE_DECK),
  // The page's own form posts it too, and lands where a visitor starts.
  native: { success: () => '/' },
  async handle({ ctx }) {
    const auth = appAuth();
    await deleteAccount(auth, { userId: ctx.actor.id, personId: ctx.actor.orgId ?? '' });
    // As a sign-out: the browser forgets the session, and everything the deck has kept in it.
    if (hasRequest()) {
      const { headers } = useRequestContext();
      headers.append('set-cookie', nobodyCookie());
      for (const [name, value] of signOutHeaders({ session: auth.sessions.policy })) {
        headers.append(name, value);
      }
    }
    return { ok: true };
  },
});
