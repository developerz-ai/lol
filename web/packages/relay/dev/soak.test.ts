import { expect, setDefaultTimeout, test } from 'bun:test';
import { descriptors, soak } from './soak';

setDefaultTimeout(180_000);

test('pages that come and go, over servers that are cut, leave nothing behind', async () => {
  const said: string[] = [];
  const log = (line: string) => void said.push(line);
  for (const { what, count, most } of await soak({ seconds: 5, boxes: 6, apart: false, log })) {
    expect(`${what} ${Math.max(count, most)}`).toBe(`${what} ${most}`);
  }
  expect(said.at(-1)).toContain('at rest');
});

test('a soak in which nobody got to work is none', async () => {
  const none = soak({ seconds: 1, boxes: 0, apart: false, log: () => undefined, workWithin: 500 });
  await expect(none).rejects.toThrow('no terminal');
});

test('where there is no /proc, as on macOS, a soak says so and goes on', () => {
  expect(descriptors('/proc/none')).toContain('not counted');
});
