// What signing in, staying signed in and leaving write. The framework's own tables (`x_users`,
// `x_sessions`) are not entities, so they are reached in SQL, here and nowhere else.
import { userActor, withChildContext } from '@ultimat3/core';
import { db as client, sql } from '@ultimat3/db';
import { db, type Person, personIdOf, withTransaction } from '@web/db';
import { MEMBER } from '../../shared/roles';
import type { GithubPerson } from './github';

/** Login, name and picture as GitHub has them today. Runs as that person: nobody is signed in yet. */
export async function savePerson(person: GithubPerson): Promise<string> {
  const id = personIdOf(person.id);
  const actor = userActor({ id, orgId: id, roles: [MEMBER] });
  await withChildContext({ actor }, () =>
    db.people.upsertAll(
      [{ id, githubId: person.id, login: person.login, name: person.name, avatar: person.avatar }],
      { onConflict: ['id'] },
    ),
  );
  return id;
}

export const personById = (id: string): Promise<Person | null> => db.people.where({ id }).one();

/**
 * A person and the account the framework keeps, or neither. Their relays go with the first, their
 * sessions and the link to GitHub with the second. The devices by hand: one may have been saved
 * since the sessions took the others along.
 */
export const deletePerson = (userId: string, id: string): Promise<void> =>
  withTransaction(async () => {
    await db.people.where({ id }).deleteAll();
    await client().execute(sql`
      with devices as (delete from x_push_subscriptions where actor_id = ${userId})
      delete from x_users where id = ${userId}::uuid`);
  });

/** Sessions not used since `before`, oldest first. The framework itself removes only those past their end. */
export async function idleSessions(before: Date, limit: number): Promise<readonly string[]> {
  const rows = await client().query<{ readonly id: string }>(sql`
    select id from x_sessions where last_seen_at < ${before}::timestamptz
    order by last_seen_at limit ${limit}`);
  return rows.map(({ id }) => id);
}
