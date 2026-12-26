// What a member's servers and pages are to each other: who is waited for, and what is written down
// when a connection breaks.
import { expect, test } from 'bun:test';
import { makeWorld } from './testing/world';

const box = { host: '203.0.113.7', port: 22, user: 'root', name: 'box-1' };

test('while a page is open each server has a channel ready, one it does not show too', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const other = await world.page();
  const server = world.ssh.at(id);
  expect(server.expected).toBe(true);
  expect(server.calls).not.toContain('watch true');
  page.socket.close();
  await other.ask('box.watch', { boxes: [] });
  expect(server.expected).toBe(true);
  other.socket.close();
  while (server.expected) await Bun.sleep(5);
});

test('a server that is lost and comes back is in the log, with why', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const server = world.ssh.at(id);
  const why = { code: 'offline', message: 'The connection to the server was lost.' };
  server.events.box({ ...server.box(), state: 'offline', why });
  server.events.box({ ...server.box(), state: 'online' });
  const lines = world.logs.filter((line) => line.includes('box-1'));
  expect(lines).toHaveLength(2);
  expect(lines[0]).toContain('box-1 is offline');
  expect(lines[0]).toContain(why.message);
  expect(lines[1]).toContain('box-1 is online, after');
});

test('a page somebody closed is no news, one whose connection broke is', async () => {
  await using world = await makeWorld();
  const [left, lost] = [await world.page(), await world.page()];
  const broken = (): readonly string[] => world.logs.filter((line) => line.includes('was lost'));
  left.socket.close(1000);
  await left.until(() => left.closed !== null);
  expect(broken()).toEqual([]);
  // Without a goodbye, as when a laptop is shut or a phone changes networks.
  (lost.socket as unknown as { terminate(): void }).terminate(); // Bun's own
  while (broken().length === 0) await Bun.sleep(5);
  expect(broken()[0]).toMatch(/a page was lost after \d+ s \(1006\)/);
});
