// The devices of a person that get messages. The framework keeps any number of them, for ever; the
// table is its own and no entity, so it is reached in SQL.
import { db, dbExecutor, sql } from '@ultimat3/db';
import { type PushSubscriptionStore, postgresPushSubscriptionStore } from '@ultimat3/pwa';

/**
 * More browsers than anybody signs in with. Each message goes to one after the other, and the relay
 * that sends it waits ten seconds for all of them.
 */
export const DEVICES_MAX = 50;

/**
 * The one that was just saved stays, and of the others those used last: a device in use is never
 * the one to go. Nor does one stay whose sign-in ended while it was saved.
 */
const dropRest = (actorId: string, saved: string): Promise<number> =>
  db().execute(sql`
    delete from x_push_subscriptions where actor_id = ${actorId} and endpoint not in (
      select device.endpoint from x_push_subscriptions device
      left join x_sessions s on s.id = device.session_id
      where device.actor_id = ${actorId} and (device.session_id is null or s.id is not null)
      order by device.endpoint = ${saved} desc,
        coalesce(s.last_seen_at, device.created_at) desc, device.created_at desc
      limit ${DEVICES_MAX})`);

/** The framework's store, with an end. */
export function deviceStore(): PushSubscriptionStore {
  const kept = postgresPushSubscriptionStore({ executor: dbExecutor() });
  return {
    ...kept,
    async save(record) {
      await kept.save(record);
      await dropRest(record.actorId, record.endpoint);
    },
  };
}
