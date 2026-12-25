// A run as lol writes it, for tests, pictures and the measure of a long one. Made up, seeded.
import type { LinkEvent } from '@web/protocol';

type Body = LinkEvent extends infer E ? (E extends LinkEvent ? Omit<E, 'at'> : never) : never;

/** Events a second apart, from a fixed start. */
export const at = (bodies: readonly Body[], start = 1_766_650_000_000): readonly LinkEvent[] =>
  bodies.map((body, index) => ({ at: start + index * 1000, ...body }) as LinkEvent);

export const say = (text: string): Body => ({ t: 'say', text });
export const words = (delta: string, agent = 'main'): Body => ({ t: 'text', agent, delta });
export const call = (
  id: string,
  name: string,
  args: Readonly<Record<string, unknown>> = {},
  agent = 'main',
): Body => ({ t: 'tool', agent, id, name, args });
export const result = (id: string, ok = true, summary = '', agent = 'main'): Body => ({
  t: 'tool_result',
  agent,
  id,
  ok,
  summary,
});
export const reply = (agent = 'main'): Body => ({
  t: 'usage',
  agent,
  model: 'router/glm-5.4',
  in: 800,
  out: 200,
  cache_read: 9000,
  cache_write: 0,
  cost_usd: 0.004,
});
export const agent = (
  id: string,
  state: 'start' | 'done',
  files: readonly string[] = [],
): Body => ({
  t: 'agent',
  id,
  role: id.split(':')[0] ?? id,
  state,
  files,
  model: 'zai/glm-5.4',
});

const PATHS = [
  'src/cart/total.ts',
  'src/cart/cart.ts',
  'src/orders/repo.ts',
  'src/orders/invoice.ts',
  'src/ui/checkout.tsx',
  'tests/cart.test.ts',
  'tests/orders.test.ts',
  'docs/orders.md',
];

const LINES = [
  'The total adds shipping twice when the cart holds a voucher.\n\nI move the rule into `total()` and cover it with a test.',
  'Both pages read the same query now, so the count cannot drift.',
  '**Decision:** the invoice keeps the price of the day it was written. A later change of a price does not touch it.',
  'The checks are green. What is left:\n\n- the empty cart\n- the rounding of the tax\n- a line in `docs/orders.md`',
  'CI found a race in the orders job. It takes the lock before it reads now.',
];

/** The same numbers every time, evenly spread. */
export const seeded = (seed: number): (() => number) => {
  let state = seed >>> 0;
  return () => {
    state = (Math.imul(state ^ (state >>> 15), 0x2c1b3c6d) + 0x9e3779b9) >>> 0;
    const mixed = Math.imul(state ^ (state >>> 12), 0x297a2d39) >>> 0;
    return (mixed ^ (mixed >>> 15)) / 2 ** 32 < 0 ? 0 : ((mixed ^ (mixed >>> 15)) >>> 0) / 2 ** 32;
  };
};

/** `count` events of a run of days: replies in pieces, bursts of calls, subagents, marks. */
export const longRun = (count: number, seed = 7): readonly LinkEvent[] => {
  const next = seeded(seed);
  const pick = <T>(items: readonly [T, ...T[]] | readonly T[]): T =>
    items[Math.floor(next() * items.length)] as T;
  const out: Body[] = [
    { t: 'hello', v: 1, lol: '1.9.0', cwd: '/home/me/workspace/acme/shop' },
    say('/goal the cart, the orders and the invoices work, with tests, in small PRs'),
  ];
  let id = 0;
  const work = (who: string): void => {
    const name = pick(['read', 'read', 'read', 'grep', 'bash', 'edit']);
    const path = pick(PATHS);
    const args =
      name === 'bash'
        ? { command: pick(['bun test', 'bunx tsc --noEmit', 'git status', 'bun run lint']) }
        : name === 'grep'
          ? { pattern: 'total', path }
          : { path };
    const key = `c${id++}`;
    const fine = next() > 0.06;
    out.push(call(key, name, args, who));
    out.push(
      result(
        key,
        fine,
        name === 'bash' ? `exit=${fine ? 0 : 1} (812 ms)` : fine ? 'ok' : 'no such file',
        who,
      ),
    );
  };
  while (out.length < count) {
    for (const piece of pick(LINES).match(/[\s\S]{1,40}/g) ?? []) out.push(words(piece));
    out.push(reply());
    for (let calls = 1 + Math.floor(next() * 7); calls > 0; calls--) work('main');
    const dice = next();
    if (dice < 0.06) {
      const name = `worker:${pick(['src/cart', 'src/orders', 'src/ui'])}`;
      out.push(agent(name, 'start', ['src/**']));
      for (let turns = 4; turns > 0; turns--) {
        out.push(words('Looking at the callers first.', name), reply(name));
        work(name);
        work(name);
      }
      out.push(agent(name, 'done'));
    } else if (dice < 0.1) {
      out.push({ t: 'judge', verdict: 'not_met', gaps: ['no test covers the empty cart'] });
    } else if (dice < 0.13) {
      out.push({
        t: 'pulse',
        done: ['cart total (#12)'],
        now: ['orders: the lock in the job'],
        next: ['invoices'],
        eta_s: 2700,
        eta_range_s: 900,
        prs: { merged: 1, open: 1 },
      });
    } else if (dice < 0.14) out.push(words('This one is cut of'), { t: 'restart', agent: 'main' });
    else if (dice < 0.15) out.push({ t: 'compact', agent: 'main', before: 610_000, after: 90_000 });
  }
  return at(out.slice(0, count));
};
