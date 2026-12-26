import { afterEach, expect, jest, test } from 'bun:test';
import { EventEmitter } from 'node:events';
import type { Opened } from './connect';
import { Trunk } from './trunk';

afterEach(() => void jest.useRealTimers());

const trunkOf = (spare: boolean) => {
  const seen = { gone: 0 };
  const client = Object.assign(new EventEmitter(), {
    exec: (_command: string, _options: object, done: (error: null, channel: unknown) => void) =>
      done(null, Object.assign(new EventEmitter(), { close: () => undefined })),
  });
  const hangUp = (): void => {
    seen.gone += 1;
  };
  const opened = { client, hangUp, hostKey: '', by: 'key' };
  return { seen, trunk: new Trunk(opened as unknown as Opened, spare) };
};

test('a connection made for one more channel goes when nobody needed it after all', async () => {
  jest.useFakeTimers();
  const [unused, used, line] = [trunkOf(true), trunkOf(true), trunkOf(false)];
  const channel = await used.trunk.channel('cat', {});
  jest.advanceTimersByTime(31_000);
  expect([unused.seen.gone, used.seen.gone, line.seen.gone]).toEqual([1, 0, 0]);
  channel?.emit('close');
  jest.advanceTimersByTime(31_000);
  expect([used.seen.gone, line.seen.gone]).toEqual([1, 0]);
});
