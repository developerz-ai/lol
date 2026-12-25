// A person: what GitHub says of them, and nothing else. No address of theirs is kept.
import { entity, seedId, text, timestamp, uuid } from '@ultimat3/entity';

export const LOGIN_MAX = 100;
export const NAME_MAX = 200;
export const URL_MAX = 500;

/**
 * Each person is a tenant of one: their id is `orgId` on the actor, so the framework itself keeps
 * every read and write of theirs to their own rows.
 */
export const people = entity('people', {
  columns: {
    id: uuid().primaryKey().tenant(),
    /** GitHub's numeric id. A login can be renamed and then taken by somebody else; this cannot. */
    githubId: text({ max: 20 }).unique(),
    login: text({ max: LOGIN_MAX }),
    name: text({ max: NAME_MAX }),
    avatar: text({ max: URL_MAX }).nullable(),
    createdAt: timestamp().defaultNow(),
    updatedAt: timestamp().defaultNow().onUpdateNow(),
  },
});

export type Person = typeof people.$row;

/** The same id for the same GitHub account at every sign-in, so nothing has to be looked up. */
export const personIdOf = (githubId: string): string => seedId(`gh:${githubId}`);
