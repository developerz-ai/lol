// This app's one `Auth`: sessions in Postgres, GitHub the only door.
import { type Auth, defineAuth, postgresAuthAdapter } from '@ultimat3/auth';
import { PROVIDER, SESSION_POLICY } from './settings';

const adapter = postgresAuthAdapter();
const read = adapter.getSessionWithUser.bind(adapter);
/**
 * A session from before holds the address and the browser it began with (`routes.ts`). Its next
 * request empties both, whichever pod wrote them; one that has no next request is swept.
 */
adapter.getSessionWithUser = async (id) => {
  const found = await read(id);
  if (found === null || (found.session.ip === null && found.session.userAgent === null)) {
    return found;
  }
  const session = await adapter.updateSession(id, { ip: null, userAgent: null });
  return session && { ...found, session };
};

// Built at import, and safe to be: the adapter asks for the database per call.
const auth = defineAuth({
  adapter,
  providers: [PROVIDER],
  session: SESSION_POLICY,
});

export const appAuth = (): Auth => auth;
