import { expect, test } from 'bun:test';
import { events } from './fit-events';

const at = Date.UTC(2026, 0);
const status = {
  t: 'status',
  at,
  eta_s: null,
  eta_range_s: null,
  tokens: 1200,
  tokens_subs: 300,
  cost_usd: null,
  prs: [1, 3],
  progress: [4, 8],
};
const read = (...lines: readonly unknown[]) => events(lines);

test('how far it is comes as two numbers, and one that is none is no status', () => {
  expect(read(status)?.[0]).toMatchObject({ t: 'status', prs: [1, 3], progress: [4, 8] });
  for (const prs of [[1], [], ['1', '3'], 4, null]) {
    expect(read({ ...status, prs })?.[0]).toBeUndefined();
  }
});

test('an estimate says so only when lol did', () => {
  expect(read({ ...status, cost_estimated: true })?.[0]).toMatchObject({ cost_estimated: true });
  expect(read({ ...status, cost_estimated: 'yes' })?.[0]).not.toHaveProperty('cost_estimated');
});

test('what a model gave a tool is kept as it is, and nothing when it is no object', () => {
  const tool = { t: 'tool', at, agent: 'main', id: '1', name: 'bash' };
  expect(read({ ...tool, args: { command: 'ls' } })?.[0]).toMatchObject({
    args: { command: 'ls' },
  });
  expect(read({ ...tool, args: 'ls' })?.[0]).toMatchObject({ args: {} });
});

test('a kind this page does not know keeps its place, one without a time does not', () => {
  expect(read({ t: 'of a newer lol', at, more: 1 })).toEqual([
    { t: 'of a newer lol', at } as never,
  ]);
  expect(read({ t: 'notice', text: 'no time' })?.[0]).toBeUndefined();
});
