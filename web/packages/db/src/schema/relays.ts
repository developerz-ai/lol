// The relays a person uses: an address and a name. What is on them stays on them.
import { entity, integer, text, timestamp, uuid } from '@ultimat3/entity';
import { people, URL_MAX } from './people';

export const RELAY_NAME_MAX = 60;

export const relays = entity('relays', {
  columns: {
    id: uuid().primaryKey(),
    personId: uuid()
      .references(() => people.id, { onDelete: 'cascade' })
      .tenant(),
    /** An origin: `https://relay.example.com`. The audience of every token made for it. */
    address: text({ max: URL_MAX }),
    name: text({ max: RELAY_NAME_MAX }),
    /** Place in the list, from 0. */
    position: integer(),
    addedAt: timestamp().defaultNow(),
  },
  indexes: [{ on: ['personId', 'address'], unique: true }, { on: ['personId', 'position', 'id'] }],
});

export type Relay = typeof relays.$row;
