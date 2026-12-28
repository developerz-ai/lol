// The island as its page mounts it: with no file. With one it is drawn over a relay, and
// `look.e2e.test.ts` looks at each kind of file in a real browser.
import { defineIslandStates } from '@ultimat3/testing';

export const lookStates = defineIslandStates({
  island: 'apps/web/app/deck/files/look/look.island.tsx',
  states: [{ id: 'default', title: 'on its own page, where there is no file', props: {} }],
});
