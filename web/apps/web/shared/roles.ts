// Who may do what. This app has one kind of person: signed in with GitHub. The framework wants a
// permission on every gated route and action, so there is one, held by one role every account has.
import { definePermissions, defineRoles } from '@ultimat3/policy';

/** Everything a signed-in person can do here, always on their own rows only. */
export const USE_DECK = 'deck:use';

export const appPermissions = definePermissions([USE_DECK]);

export const MEMBER = 'member';

export const roles = defineRoles({
  [MEMBER]: { description: 'Signed in with GitHub.', grants: [USE_DECK] },
});
