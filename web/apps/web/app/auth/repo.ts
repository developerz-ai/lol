// What signing in, staying signed in and leaving write. The framework's own tables (`x_users`,
// `x_sessions`) are not entities, so they are reached in SQL, here and nowhere else.
import { userActor, withChildContext } from '@ultimat3/core';
import { db as client, sql } from '@ultimat3/db';
import { db, type Person, personIdOf } from '@web/db';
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

/** The relays go with it. */
export const deletePerson = (id: string): Promise<number> => db.people.where({ id }).deleteAll();

/** The account the framework keeps: its sessions and its link to GitHub go with it. */
export const deleteUser = (userId: string): Promise<number> =>
  client().execute(sql`delete from x_users where id = ${userId}::uuid`);

/** Sessions not used since `before`, oldest first. The framework itself removes only those past their end. */
export async function idleSessions(before: Date, limit: number): Promise<readonly string[]> {
  const rows = await client().query<{ readonly id: string }>(sql`
    select id from x_sessions where last_seen_at < ${before}::timestamptz
    order by last_seen_at limit ${limit}`);
  return rows.map(({ id }) => id);
}
