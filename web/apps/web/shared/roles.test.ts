import { expandRoles, isKnownPermission } from '@ultimat3/policy';
import { expect, unitTest } from '@ultimat3/testing';
import { MEMBER, roles, USE_DECK } from './roles';

unitTest('a role nobody declared grants nothing', () => {
  expect(expandRoles(['admin'], roles)).toEqual([]);
});

unitTest('everybody signed in may use the deck, and nothing beside it', () => {
  expect(expandRoles([MEMBER], roles)).toEqual([USE_DECK]);
  expect(isKnownPermission(USE_DECK)).toBe(true);
});
