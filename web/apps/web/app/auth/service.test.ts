import { postgresAuthAdapter } from '@ultimat3/auth';
import { db, sql } from '@ultimat3/db';
import { expect, unitTest } from '@ultimat3/testing';
import { api } from '../../api';
import { useDatabase } from '../../test/database';
import { githubPerson, signedIn } from '../../test/people';

useDatabase();

/** Every row anywhere that has to do with this person. */
const rowsOf = async (userId: string, personId: string): Promise<number> => {
  const row = await db().one<{ n: number }>(sql`
    select (select count(*) from x_users where id = ${userId}::uuid)
         + (select count(*) from x_sessions where user_id = ${userId}::uuid)
         + (select count(*) from people where id = ${personId}::uuid)
         + (select count(*) from relays where person_id = ${personId}::uuid)
         + (select count(*) from x_push_subscriptions where actor_id = ${userId}) as n`);
  return Number(row?.n);
};

unitTest('an account goes whole or not at all', async () => {
  const ada = await signedIn(githubPerson(3, 'ada'));
  await api.actions.relayAdd.as(ada, { address: 'relay.example.com' });
  // The last of the deletes is refused, as when the hub is killed before it.
  await db().execute(sql`create table holds (user_id uuid references x_users (id))`);
  await db().execute(sql`insert into holds values (${ada.id}::uuid)`);
  try {
    const gone = api.actions.accountDelete.as(ada, {}).then(
      () => true,
      () => false,
    );
    expect(await gone).toBe(false);
    expect(await rowsOf(ada.id, ada.orgId ?? '')).toBe(3);
  } finally {
    await db().execute(sql`drop table holds`);
  }
  await api.actions.accountDelete.as(ada, {});
  expect(await rowsOf(ada.id, ada.orgId ?? '')).toBe(0);
});

unitTest('deleting an account takes every row of it, and none of anybody else', async () => {
  const [ada, bob] = [
    await signedIn(githubPerson(1, 'ada')),
    await signedIn(githubPerson(2, 'bob')),
  ];
  const adapter = postgresAuthAdapter();
  for (const actor of [ada, bob]) {
    await api.actions.relayAdd.as(actor, { address: 'relay.example.com' });
    await adapter.createSession({
      id: `s-${actor.id}`,
      userId: actor.id,
      tokenHash: 'hash',
      createdAt: new Date(),
      absoluteExpiresAt: new Date(Date.now() + 1000),
      lastSeenAt: new Date(),
      ip: null,
      userAgent: null,
      mfaSatisfied: true,
    });
    // One that was saved while the account went, when its sessions had taken the others along.
    await db().execute(sql`
      insert into x_push_subscriptions (endpoint, actor_id, p256dh, auth, locale, time_zone)
      values (${`https://push.example.com/${actor.id}`}, ${actor.id}, '', '', 'en', 'UTC')`);
  }
  expect(await rowsOf(ada.id, ada.orgId ?? '')).toBe(5);
  await api.actions.accountDelete.as(ada, {});
  expect(await rowsOf(ada.id, ada.orgId ?? '')).toBe(0);
  expect(await rowsOf(bob.id, bob.orgId ?? '')).toBe(5);
});
