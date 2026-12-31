// What a lol wrote while it worked on a shop: a run as people see it, with everything in it that
// the agent view has to show. Made up.
import type { LinkEvent, Measured, TodoItem } from '@web/protocol';
import { agent, at, call, reply, result, say, words } from '../session/sample';

export const DIR = '/home/me/workspace/acme/shop';
const SUBS = ['worker:src/orders', 'worker:src/ui'] as const;

const todo = (done: number): readonly TodoItem[] =>
  [
    ['The total counts shipping once', 'cart total'],
    ['A test for the voucher', 'cart total'],
    ['The empty cart says what to do', 'cart total'],
    ['The orders job takes the lock before it reads', 'orders'],
    ['The invoice keeps the price of its day', 'orders'],
    ['Checkout shows the tax by rate', 'checkout'],
    ['docs/orders.md says how a refund works', 'checkout'],
  ].map(([text = '', pr = ''], index) => ({
    text,
    pr,
    state: index < done ? 'done' : index === done ? 'in_progress' : 'pending',
  }));

const CART = [
  {
    number: 12,
    state: 'merged',
    title: 'cart: shipping counts once',
    url: 'https://github.com/acme/shop/pull/12',
  },
  {
    number: 13,
    state: 'open',
    title: 'orders: lock before read',
    url: 'https://github.com/acme/shop/pull/13',
  },
];

export const GOAL =
  '/goal The cart total is wrong with a voucher, orders are sometimes written twice, and checkout should show the tax by rate. Small PRs, tests for each.';

/** The run in the middle of its work: three pull requests, two agents, four of seven things done. */
export const working = (now: number): readonly LinkEvent[] => {
  const bodies = [
    { t: 'hello', v: 1, lol: '1.9.0', cwd: DIR },
    say(GOAL),
    { t: 'state', state: 'working' },
    words('I look at the cart and the orders job first.'),
    reply(),
    call('a1', 'read', { path: `${DIR}/src/cart/total.ts` }),
    result('a1', true, '1: import { money } from "../money";'),
    call('a2', 'read', { path: `${DIR}/src/cart/cart.ts` }),
    result('a2'),
    call('a3', 'read', { path: `${DIR}/src/orders/job.ts` }),
    result('a3'),
    call('a4', 'grep', { pattern: 'shipping', path: `${DIR}/src` }),
    result('a4', true, 'src/cart/total.ts'),
    call('a5', 'bash', { command: `cd ${DIR} && bun test`, description: 'Run the tests' }),
    result('a5', true, 'exit=0 (6120 ms)'),
    { t: 'todo', items: todo(0) },
    words(
      'Three separate causes:\n\n1. `total()` adds shipping before **and** after the voucher.\n2. The orders job reads the queue before it holds the lock, so two workers can take one order.\n3. Checkout never had the tax by rate; the numbers are there already.\n\nI fix the cart myself and give orders and checkout to one agent each.',
    ),
    reply(),
    agent(SUBS[0], 'start', ['src/orders/**', 'tests/orders.test.ts']),
    agent(SUBS[1], 'start', ['src/ui/**']),
    call('b1', 'edit', {
      path: `${DIR}/src/cart/total.ts`,
      edits: [
        {
          old: '  const sum = items + shipping;\n  return voucher ? sum - voucher.amount + shipping : sum;',
          new: '  const sum = items + shipping;\n  return voucher ? sum - voucher.amount : sum;',
        },
      ],
    }),
    result('b1', true, 'ok: 1 edits, +1 −1'),
    call('b2', 'write', {
      path: `${DIR}/tests/voucher.test.ts`,
      content:
        "test('a voucher does not add shipping twice', () => {\n  expect(total(cart, voucher)).toBe(4200);\n});",
    }),
    result('b2', true, 'wrote 3 lines'),
    call('b3', 'bash', { command: 'bun test tests/voucher.test.ts' }),
    result('b3', false, 'exit=1 (840 ms)'),
    words('The job reads first and locks after it. I turn that round.', SUBS[0]),
    reply(SUBS[0]),
    call('s1', 'read', { path: `${DIR}/src/orders/job.ts` }, SUBS[0]),
    result('s1', true, '', SUBS[0]),
    call('s2', 'edit', { path: `${DIR}/src/orders/job.ts`, edits: [] }, SUBS[0]),
    result('s2', true, 'ok: 2 edits, +14 −6', SUBS[0]),
    call('b4', 'read', { path: `${DIR}/tests/fixtures/cart.ts` }),
    result('b4'),
    call('b5', 'edit', { path: `${DIR}/tests/fixtures/cart.ts`, edits: [] }),
    result('b5', true, 'ok: 1 edits, +2 −1'),
    call('b6', 'bash', { command: 'bun test tests/voucher.test.ts' }),
    result('b6', true, 'exit=0 (790 ms)'),
    { t: 'todo', items: todo(2) },
    words('The fixture had the old total in it. The test is green now, for the right reason.'),
    reply(),
    call('c1', 'pr_write', { action: 'create', title: 'cart: shipping counts once' }),
    result('c1', true, '#12 https://github.com/acme/shop/pull/12'),
    { t: 'prs', prs: [{ ...CART[0], state: 'open' }] },
    call('c2', 'pr', { action: 'wait', pr: 12 }),
    result('c2', true, 'waits in the background: bg_1'),
    {
      t: 'pulse',
      done: ['cart: shipping counts once (#12)'],
      now: ['orders: the lock (worker)', 'checkout: tax by rate (worker)'],
      next: ['the empty cart', 'docs'],
      eta_s: 1500,
      eta_range_s: 400,
      prs: { merged: 0, open: 1 },
    },
    { t: 'wait', provider: 'openrouter', since: '2026-12-25T10:00:00Z', why: '503' },
    { t: 'wait_over', provider: 'openrouter', answered: true },
    { t: 'notice', text: '▶ failover: openrouter/glm-5.4 → zai/glm-5.4 (503)' },
    say('the empty cart should link to the sale, not to the start page'),
    words('Noted: the empty cart links to `/sale`. It goes into the same pull request.'),
    reply(),
    call('d1', 'edit', { path: `${DIR}/src/ui/empty-cart.tsx`, edits: [] }),
    result('d1', true, 'ok: 1 edits, +3 −2'),
    call('d2', 'bash', { command: 'bun run verify' }),
    result('d2', true, 'exit=0 (48210 ms)'),
    call('d3', 'pr_write', { action: 'merge', pr: 12 }),
    result('d3', true, 'merged #12'),
    { t: 'prs', prs: CART },
    { t: 'todo', items: todo(4) },
    call('s3', 'bash', { command: 'bun test tests/orders.test.ts' }, SUBS[0]),
    result('s3', true, 'exit=0 (2100 ms)', SUBS[0]),
    agent(SUBS[0], 'done'),
    { t: 'compact', agent: 'main', before: 182_000, after: 41_000 },
    words(
      '#12 is merged. The orders agent is done: the job holds the lock before it reads, with a test that starts two workers at once.\n\n| Check | Before | Now |\n|---|---|---|\n| two workers, one order | written twice | once |\n| 100 orders | 34 s | 31 s |\n\nNext I look at what checkout needs.',
    ),
    reply(),
    words('The rates are in `Tax.byRate`. I add a row for each.', SUBS[1]),
    reply(SUBS[1]),
    call('u1', 'edit', { path: `${DIR}/src/ui/checkout.tsx`, edits: [] }, SUBS[1]),
    result('u1', true, 'ok: 1 edits, +22 −4', SUBS[1]),
    call('u2', 'bash', { command: 'bun test tests/checkout.test.tsx' }, SUBS[1]),
    call('e1', 'read', { path: `${DIR}/src/orders/invoice.ts` }),
    result('e1'),
    call('e2', 'bash', { command: 'bunx tsc --noEmit' }),
  ] as Parameters<typeof at>[0];
  return at(bodies, now - bodies.length * 1000);
};

export const measured: Measured = {
  elapsed_s: 2460,
  tokens: 1_240_000,
  tokens_subs: 860_000,
  cost_usd: 6.1,
  verified: ['bun run verify', 'bun test tests/orders.test.ts'],
  failed: [],
  unknown: ['bun run e2e: not run, there is no browser on this server'],
  prs: [
    ...CART.map((pr) => ({ ...pr, state: 'merged' })),
    {
      number: 14,
      state: 'open',
      title: 'checkout: tax by rate',
      url: 'https://github.com/acme/shop/pull/14',
    },
  ],
  timings: ['bun test 34 s → 31 s'],
};

export const REPORT =
  'The cart total, the double orders and the tax are fixed, each in its own pull request.\n\n- **Cart** (#12): shipping counts once, also with a voucher.\n- **Orders** (#13): the job holds the lock before it reads. A test starts two workers on one order.\n- **Checkout** (#14): one row for each tax rate. It waits for your review, since it changes what customers see.\n\nThe empty cart links to `/sale`, as you said.';

/** The same run, over. */
export const done = (now: number): readonly LinkEvent[] => [
  ...working(now - 60_000),
  ...at(
    [
      result('e2', true, 'exit=0 (3100 ms)'),
      agent(SUBS[1], 'done'),
      { t: 'todo', items: todo(7) },
      { t: 'prs', prs: measured.prs },
      words(REPORT),
      reply(),
      { t: 'judge', verdict: 'met', gaps: [] },
      { t: 'done', state: 'done', report: REPORT, measured },
      { t: 'state', state: 'done' },
    ],
    now - 9000,
  ),
];

/** The provider wants money: only a person can go on. */
export const blocked = (now: number): readonly LinkEvent[] => [
  ...working(now - 60_000).slice(0, 34),
  ...at(
    [
      {
        t: 'done',
        state: 'blocked',
        report:
          'openrouter: 402, no credit left\n\nfix: add credit, or `/model` for another one; then: go on',
      },
      { t: 'state', state: 'blocked', reason: 'openrouter: 402, no credit left' },
    ],
    now - 5000,
  ),
];

export const QUESTIONS = [
  {
    q: 'Which host serves the docs?',
    options: ['GitHub Pages', 'Netlify', 'The shop itself, under /docs'],
    why: 'the deploy job differs',
  },
  { q: 'Keep the old addresses?', options: ['Yes, redirect them', 'No'] },
];

export const asking = (now: number, until: number | null): readonly LinkEvent[] =>
  at(
    [
      say('/goal The docs get a site of their own, built and deployed by CI'),
      { t: 'state', state: 'working' },
      words('I look at what is there first.'),
      reply(),
      call('a', 'glob', { pattern: 'docs/**/*.md' }),
      result('a', true, 'docs/README.md'),
      call('b', 'read', { path: `${DIR}/docs/README.md` }),
      result('b'),
      { t: 'state', state: 'asking' },
      { t: 'ask', questions: QUESTIONS, until },
    ],
    now - 10_000,
  );

/** The list of a run of days: most of it is behind. */
export const LONG_LIST: readonly TodoItem[] = Array.from({ length: 60 }, (_, at) => ({
  text: `${['The cart', 'The orders job', 'An invoice', 'The checkout'][at % 4]} ${
    ['keeps its price', 'has a test', 'says what is wrong', 'reads no table twice'][
      Math.floor(at / 4) % 4
    ]
  } (part ${Math.floor(at / 16) + 1})`,
  state: at < 42 ? 'done' : at === 43 ? 'in_progress' : 'pending',
}));
