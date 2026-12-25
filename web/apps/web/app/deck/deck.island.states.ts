// The island as the page mounts it. Everything it shows comes from relays, so its pictures with
// servers in them are the stage's (`stage.island.states.ts`).
import { defineIslandStates } from '@ultimat3/testing';
import type { DeckProps } from './deck.island';

export const deckStates = defineIslandStates({
  island: 'apps/web/app/deck/deck.island.tsx',
  states: [
    {
      id: 'default',
      title: 'before the hub answered, on a first visit',
      props: {} satisfies DeckProps,
    },
  ],
});
