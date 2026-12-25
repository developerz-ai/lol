// This app's one `Auth`: sessions in Postgres, GitHub the only door.
import { type Auth, defineAuth, postgresAuthAdapter } from '@ultimat3/auth';
import { PROVIDER, SESSION_POLICY } from './settings';

// Built at import, and safe to be: the adapter asks for the database per call.
const auth = defineAuth({
  adapter: postgresAuthAdapter(),
  providers: [PROVIDER],
  session: SESSION_POLICY,
});

export const appAuth = (): Auth => auth;
