// The signed-in person behind a request, whole.
import type { Ctx } from '@ultimat3/core';
import { AccountGoneError } from './errors';
import { personById } from './repo';

export interface AccountView {
  readonly userId: string;
  readonly personId: string;
  readonly githubId: string;
  readonly login: string;
  readonly name: string;
  readonly avatar: string | null;
}

/** A session whose person is gone (deleted in another tab, this very moment) is nobody's. */
export async function theAccount(ctx: Ctx): Promise<AccountView> {
  const personId = ctx.actor.orgId;
  const person = personId === undefined ? null : await personById(personId);
  if (person === null) throw new AccountGoneError();
  const { id, githubId, login, name, avatar } = person;
  return { userId: ctx.actor.id, personId: id, githubId, login, name, avatar };
}
