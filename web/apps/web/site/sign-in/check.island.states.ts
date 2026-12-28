import { defineIslandStates } from '@ultimat3/testing';
import type { CheckProps } from './check.island';

export const checkStates = defineIslandStates({
  island: 'apps/web/site/sign-in/check.island.tsx',
  states: [
    {
      id: 'default',
      title: 'before it was pressed',
      props: {
        page: 'data:text/html,',
        siteKey: '10000000-ffff-ffff-ffff-000000000001',
        title: 'Check that you are a person',
        waits: 'One moment, a short check is loading.',
        passed: 'Checked. On to GitHub…',
      } satisfies CheckProps,
    },
  ],
});
