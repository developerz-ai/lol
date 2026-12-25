import { expect, test } from 'bun:test';
import type { Step, StepId } from '@web/protocol';
import { isReady } from './ready';

const steps = (over: Partial<Record<StepId, Step['state']>> = {}): readonly Step[] =>
  (['connect', 'system', 'memory', 'lol', 'providers', 'github', 'workspace'] as const).map(
    (id) => ({ id, state: over[id] ?? 'done' }),
  );

test('a server without lol, without a provider or out of reach takes no task', () => {
  expect(isReady({ state: 'online', setup: steps({ lol: 'failed' }) })).toBe(false);
  expect(isReady({ state: 'online', setup: steps({ providers: 'failed' }) })).toBe(false);
  expect(isReady({ state: 'online', setup: steps({ workspace: 'todo' }) })).toBe(false);
  expect(isReady({ state: 'offline', setup: steps() })).toBe(false);
});

test('one without GitHub or more memory does', () => {
  expect(isReady({ state: 'online', setup: steps() })).toBe(true);
  const setup = steps({ github: 'failed', memory: 'skipped' });
  expect(isReady({ state: 'online', setup })).toBe(true);
});
