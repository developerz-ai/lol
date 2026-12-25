// People for tests: a signed-in actor whose row exists, made the way a sign-in makes it.

import { postgresAuthAdapter } from '@ultimat3/auth';
import { type Actor, ctxOf, runWithContext, userActor } from '@ultimat3/core';
import type { GithubPerson } from '../app/auth/github';
import { savePerson } from '../app/auth/repo';
import { MEMBER } from '../shared/roles';

export const githubPerson = (id: number, login: string): GithubPerson => ({
  id: String(id),
  login,
  name: `${login} of tests`,
  avatar: `https://avatars.example.com/${id}`,
});

export async function signedIn(person: GithubPerson): Promise<Actor> {
  const personId = await runWithContext(ctxOf({}), () => savePerson(person));
  const user = await postgresAuthAdapter().createUser({
    id: crypto.randomUUID(),
    email: `gh-${person.id}@github.invalid`,
    passwordHash: null,
    orgId: personId,
    roles: [MEMBER],
    scopes: [],
    externalId: `gh:${person.id}`,
    emailVerifiedAt: new Date(),
    createdAt: new Date(),
  });
  return userActor({ id: user.id, orgId: personId, roles: [MEMBER] });
}
