// The order of servers in every list.
import type { Box } from '@web/protocol';

const names = new Intl.Collator(undefined, { numeric: true, sensitivity: 'base' });

/** As a person looks one up: `box-2` before `box-10`, `API` beside `api`; of one name by id. */
export const byName = (a: Pick<Box, 'id' | 'name'>, b: Pick<Box, 'id' | 'name'>): number =>
  names.compare(a.name, b.name) || (a.id < b.id ? -1 : 1);
