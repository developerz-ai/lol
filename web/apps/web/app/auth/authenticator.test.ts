import { createSession, defineAuth, memoryAuthAdapter, sessionCookie } from '@ultimat3/auth';
import { expect, unitTest } from '@ultimat3/testing';
import { sessionAuthenticator } from './authenticator';
import { SESSION_POLICY } from './settings';

const adapter = memoryAuthAdapter();
const auth = defineAuth({ adapter, session: SESSION_POLICY });
const who = sessionAuthenticator(() => auth);
const withCookie = (value: string | null) => ({ cookie: () => value });

const user = await adapter.createUser({
  id: crypto.randomUUID(),
  email: 'gh-1@github.invalid',
  passwordHash: null,
  orgId: null,
  roles: [],
  scopes: [],
  externalId: 'gh:1',
  emailVerifiedAt: new Date(),
  createdAt: new Date(),
});

unitTest('no cookie, an empty one and a made-up one are nobody, not an error', async () => {
  for (const value of [null, '', 'made.up', 'nonsense']) {
    expect(await who(withCookie(value))).toBeNull();
  }
});

unitTest('a database that does not answer is an error, not a visitor', async () => {
  const down = sessionAuthenticator(() => ({
    ...auth,
    get adapter(): never {
      throw new TypeError('down');
    },
  }));
  await expect(down(withCookie('a.b'))).rejects.toThrow('down');
});

unitTest('a session is its person until 90 days without use', async () => {
  const { token, session } = await createSession(auth.sessions, { userId: user.id });
  expect((await who(withCookie(token)))?.id).toBe(user.id);
  expect(sessionCookie(token, auth.sessions.policy)).toContain('__Host-x_session=');
  const days = (n: number): Date => new Date(auth.clock.now().getTime() - n * 24 * 60 * 60 * 1000);
  await adapter.updateSession(session.id, { lastSeenAt: days(89) });
  expect((await who(withCookie(token)))?.id).toBe(user.id);
  await adapter.updateSession(session.id, { lastSeenAt: days(91) });
  expect(await who(withCookie(token))).toBeNull();
});
