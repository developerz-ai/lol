import { defineIslandStates } from '@ultimat3/testing';
import { RELAY_INSTALL } from '../shared/relay-install';
import type { CopyProps } from './copy.island';

export const copyStates = defineIslandStates({
  island: 'apps/web/site/copy.island.tsx',
  states: [
    {
      id: 'default',
      title: 'before it was pressed',
      props: {
        value: RELAY_INSTALL,
        copied: 'Copied',
      } satisfies CopyProps,
    },
  ],
});
