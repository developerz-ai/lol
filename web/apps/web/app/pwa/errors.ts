import { defineError } from '@ultimat3/core/page';

export const WorkerRuleError = defineError({
  code: 'X_LOL_WORKER_RULE',
  title: 'the service worker has no rule for the deck',
  status: 500,
  cause: () => 'the framework writes sw.js in another shape than front-door.ts knows',
  fix: () => "curl -s localhost:4300/sw.js | grep RULES=   # then give DECK_RULE that rule's text",
});
