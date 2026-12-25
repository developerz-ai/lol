// Schema, migrations and the typed handle — no business logic lives in this package.
export type { DbClient, SqlFragment } from '@ultimat3/db';
export { sql, withTransaction } from '@ultimat3/db';
export type { Db } from './client';
export { db, driver, selectDriver } from './client';
export {
  type KeptFile,
  keptFiles,
  LOGIN_MAX,
  NAME_MAX,
  type Person,
  people,
  personIdOf,
  RELAY_NAME_MAX,
  type Relay,
  relays,
  URL_MAX,
} from './schema';
