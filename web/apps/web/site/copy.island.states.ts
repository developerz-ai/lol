import { defineIslandStates } from '@ultimat3/testing';
import type { CopyProps } from './copy.island';

export const copyStates = defineIslandStates({
  island: 'apps/web/site/copy.island.tsx',
  states: [
    {
      id: 'default',
      title: 'before it was pressed',
      props: {
        value: 'curl -fsSL https://lol.developerz.ai/relay.sh | sh',
        copied: 'Copied',
      } satisfies CopyProps,
    },
  ],
});
