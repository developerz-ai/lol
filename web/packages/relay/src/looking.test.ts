// Who is told of a session, and by whom it is taken for looked at.
import { expect, test } from 'bun:test';
import { makeWorld } from './testing/world';

const box = { host: '203.0.113.7', port: 22, user: 'root' };

test('a lol in a terminal is told as well, and only what is in front of somebody is not', async () => {
  await using world = await makeWorld();
  const page = await world.page(1, { notify: 'notify-1' });
  const { id } = await page.ask('box.add', { ...box, name: 'shop' });
  const host = world.ssh.at(id);
  const shell = { kind: 'shell', runs: 'lol' } as const;
  const session = host.tell(1, 'working', shell).id;
  await page.ask('term.open', { session, cols: 80, rows: 24 });
  host.tell(1, 'done', shell);
  expect(world.notices).toHaveLength(0); // a page that does not say what it shows
  host.tell(1, 'working', shell);
  await page.ask('session.look', { sessions: [`${id}.2`] });
  host.tell(1, 'done', shell); // open, and behind another
  expect(world.notices.map(({ notice }) => notice)).toEqual([
    { title: 'acme/shop: done', body: 'shop', session },
  ]);
  host.tell(1, 'working', shell);
  await page.ask('session.look', { sessions: [session] });
  host.tell(1, 'asking', shell);
  expect(world.notices).toHaveLength(1);
  await page.ask('session.look', { sessions: [] });
  host.tell(1, 'working', shell);
  host.tell(1, 'blocked', shell);
  expect(world.notices).toHaveLength(2);
});
