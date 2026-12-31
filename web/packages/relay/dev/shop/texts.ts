// A small shop, as its last commit has it and as an agent has left it since: what every repository of a
// scripted server is made of. The terminals and the tests of the page name some of these files.
import { policyBefore, policyNow } from './policy';

type Texts = Readonly<Record<string, string>>;

/** The same in both. */
const SAME: Texts = {
  'README.md': '# shop\n\nOrders, and what becomes of them.\n',
  'package.json': '{\n  "name": "shop",\n  "type": "module"\n}\n',
  'src/index.ts': "export { refund } from './refund';\nexport { change } from './change';\n",
  'src/order.ts':
    'export interface Order {\n  readonly packedAt: number | null;\n  readonly lines: readonly { readonly refunded: number }[];\n}\n',
  'src/money.ts':
    "export interface Money {\n  readonly minor: number;\n  readonly currency: 'EUR' | 'CHF' | 'USD';\n}\n\nexport const cents = (money: Money): number => money.minor;\n",
  'src/receipt.tsx':
    'import { cents, type Money } from \'./money\';\n\nconst TAX = 0.19;\n\n// One line for each thing that was sent back.\nexport function Receipt(props: { readonly total: Money }) {\n  const due = Math.round(cents(props.total) * TAX);\n  return <p class="receipt">{due / 100} EUR</p>;\n}\n',
  'src/receipt.css': '.receipt {\n  color: #1a7f37;\n  margin: 0 auto; /* in the middle */\n}\n',
  'src/orders/page.tsx':
    "import type { Order } from '../order';\nimport { needsPerson } from './policy';\n\nexport function OrderPage(props: { readonly order: Order }) {\n  return <main>{needsPerson(props.order) ? <p>Somebody looks at it</p> : null}</main>;\n}\n",
  'db/schema.sql':
    "-- What is given back, and why.\ncreate table refunds (\n  id uuid primary key,\n  cents bigint not null check (cents > 0),\n  reason text default 'damaged'\n);\n",
  'docs/orders.md': '# Orders\n\nAn order can be changed until it is packed.\n',
  'bin/deploy': '#!/usr/bin/env bash\nset -euo pipefail\n\necho "to $1" # stage or live\n',
  '.github/workflows/ci.yml':
    'name: ci\non: [push]\njobs:\n  test:\n    runs-on: ubuntu-24.04 # as the servers\n    steps:\n      - run: bun test\n',
  Dockerfile: 'FROM oven/bun:1.5\nWORKDIR /app\nCOPY . .\nCMD ["bun", "src/index.ts"]\n',
};

const windowed = (days: number, more = ''): string =>
  `import { WINDOWS } from './policy';\n\n/** The longest time anybody has, in days. */\nexport const longest = (): number =>\n  Math.max(${days}, ...WINDOWS.map((one) => one.days));\n\n/** The countries where the way back costs nothing. */\nexport const freeIn = (): readonly string[] =>\n  WINDOWS.filter((one) => one.isFree).map((one) => one.country);\n${more}`;

/** The last commit. */
export const COMMIT: Texts = {
  ...SAME,
  'src/refund.ts':
    "import type { Order } from './order';\n\nexport const refund = (order: Order): number => {\n  let sum = 0;\n  for (const line of order.lines) sum += line.refunded;\n  return sum;\n};\n",
  'src/orders/policy.ts': policyBefore,
  'src/orders/edit.ts':
    "import type { Order } from '../order';\n\nexport const edit = (order: Order, lines: Order['lines']): Order => {\n  if (order.packedAt !== null) return order;\n  return { ...order, lines };\n};\n",
  'src/orders/return-window.ts': windowed(14),
  'src/legacy/credit.ts':
    "// Credit notes by hand. The shop makes them by itself now.\nexport const credit = (cents: number): string => {\n  const euros = (cents / 100).toFixed(2);\n  return 'Credit of ' + euros + ' EUR';\n};\n",
  'tests/refund.test.ts':
    "import { expect, test } from 'bun:test';\nimport { refund } from '../src/refund';\n\ntest('nothing was sent back', () => {\n  expect(refund({ packedAt: 1, lines: [] })).toBe(0);\n});\n",
};

/** What is there now. */
export const NOW: Texts = {
  ...SAME,
  'src/refund.ts':
    "import type { Order } from './order';\n\n/** What is given back, in cents. */\nexport const refund = (order: Order): number =>\n  order.lines.reduce((sum, line) => sum + line.refunded, 0);\n",
  'src/change.ts':
    "import type { Order } from './order';\n\n/** Only until it is packed. */\nexport const canChange = (order: Order): boolean => order.packedAt === null;\n",
  'src/orders/policy.ts': policyNow,
  'src/orders/edit.ts':
    "import { canChange } from '../change';\nimport type { Order } from '../order';\n\nexport const edit = (order: Order, lines: Order['lines']): Order | null =>\n  canChange(order) ? { ...order, lines } : null;\n",
  'src/orders/reasons.ts':
    "/** Why something comes back, as the customer picks it. */\nexport const REASONS = {\n  damaged: { label: 'It came damaged', isOurs: true },\n  wrong: { label: 'It is not what I ordered', isOurs: true },\n  size: { label: 'It does not fit', isOurs: false },\n} as const;\n\nexport type Reason = keyof typeof REASONS;\n",
  'src/orders/window.ts': windowed(
    30,
    "\n/** For the page of the shop. */\nexport const inWords = (): string => 'up to ' + longest() + ' days';\n",
  ),
  'db/migrations/0004_reasons.sql':
    "alter table refunds alter column reason drop default;\nalter table refunds add constraint known_reason\n  check (reason in ('damaged', 'wrong', 'size'));\n",
  'tests/refund.test.ts':
    "import { expect, test } from 'bun:test';\nimport { mayReturn } from '../src/orders/policy';\nimport { refund } from '../src/refund';\n\ntest('nothing was sent back', () => {\n  expect(refund({ packedAt: 1, lines: [] })).toBe(0);\n});\n\ntest('what came damaged goes back for free', () => {\n  const order = { packedAt: 1, lines: [] };\n  const ask = { order, kind: 'food', country: 'ch', reason: 'damaged', arrivedAt: 0, now: 1 } as const;\n  expect(mayReturn(ask)).toEqual({ ok: true, isFree: true });\n});\n",
};

/** The new name and the old one, of what an agent has told git about. */
export const RENAMED: readonly (readonly [now: string, was: string])[] = [
  ['src/orders/window.ts', 'src/orders/return-window.ts'],
];

const more = ['late', 'twice', 'gift', 'colour'];
const labels: Texts = {
  late: 'It came too late',
  twice: 'It came twice',
  gift: 'It was a gift',
  colour: 'It looked different',
};

type Turn = readonly [name: string, edit: (text: string) => string];

/** What the agent goes on with, one after the other and then from the start: each is another change. */
export const TURNS: readonly Turn[] = [
  [
    'src/orders/reasons.ts',
    (text) => {
      const next = more.find((name) => !text.includes(`  ${name}: {`));
      if (next === undefined) {
        return text
          .split('\n')
          .filter((line) => !more.some((name) => line.startsWith(`  ${name}: {`)))
          .join('\n');
      }
      const line = `  ${next}: { label: '${labels[next]}', isOurs: ${next === 'late'} },\n`;
      return text.replace('} as const;', `${line}} as const;`);
    },
  ],
  [
    'src/orders/policy.ts',
    (text) =>
      text.replace(/const GRACE_DAYS = (\d+);/, (_, days: string) => {
        const next = (Number(days) % 9) + 1;
        return `const GRACE_DAYS = ${next};`;
      }),
  ],
  [
    'tests/refund.test.ts',
    (text) => {
      const added =
        "\ntest('a gift card stays', () => {\n  expect(isFinal('gift-card')).toBe(true);\n});\n";
      return text.includes(added) ? text.replace(added, '') : text + added;
    },
  ],
];
