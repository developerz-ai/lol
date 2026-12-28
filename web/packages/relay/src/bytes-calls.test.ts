// Parts of files on their way to a page, on real sockets: one after the other, none for a page that
// is gone, and a terminal beside them that is never held for their sake.
import { expect, test } from 'bun:test';
import { MAX_PART_BYTES } from '@web/protocol';
import { whenRead } from './box/bytes';
import { Page } from './page';
import { makeWorld } from './testing/world';

const box = { host: '203.0.113.7', port: 22, user: 'root' };
const part = (length: number) => ({
  bytes: Buffer.from(crypto.getRandomValues(new Uint8Array(Math.min(length, 65_536)))).toString(
    'base64',
  ),
  size: 1_000_000,
  stamp: '1-2.5',
});

test('a part is asked of the server that was named, checked first', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  host.part = (_at, length) => ({ ...part(3), size: length });
  const got = await page.ask('files.bytes', { box: id, path: '/w/a', at: 5, length: 3 });
  expect(got).toMatchObject({ size: 3, stamp: '1-2.5' });
  expect(host.calls.at(-1)).toBe('files.bytes "/w/a" 5 3');
  const before = host.calls.length;
  for (const wrong of [
    { at: -1, length: 1 },
    { at: 0.5, length: 1 },
    { at: 0, length: MAX_PART_BYTES + 1 },
    { at: 0, length: 1, stamp: '$(id)' },
  ]) {
    const refused = await page.refused('files.bytes', { box: id, path: '/w/a', ...wrong });
    expect(refused.code).toBe('invalid');
  }
  expect(host.calls).toHaveLength(before);
});

test('of many asked for at once one is read at a time, and none once the page is gone', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const first = Promise.withResolvers<void>();
  let running = 0;
  let most = 0;
  host.part = async () => {
    running += 1;
    most = Math.max(most, running);
    if (host.calls.filter((call) => call.startsWith('files.bytes')).length === 3) {
      await first.promise;
    }
    await Bun.sleep(1);
    running -= 1;
    return part(1000);
  };
  const reads = () => host.calls.filter((call) => call.startsWith('files.bytes')).length;
  for (let at = 0; at < 20; at += 1) {
    void page.refused('files.bytes', { box: id, path: '/w/a', at, length: 1000 });
  }
  while (reads() < 3) await Bun.sleep(1);
  // The window is closed, or the tab: what was still to come is never asked of the server.
  page.socket.close();
  await page.until(() => page.closed !== null);
  await Bun.sleep(20);
  first.resolve();
  await Bun.sleep(50);
  expect([reads(), most]).toEqual([3, 1]);
});

test('on a slow line a terminal beside it is never held for a file', async () => {
  const wire = { waits: 0, sent: 0 };
  const page = new Page(
    {
      send: (data) => {
        wire.waits += data.length;
        wire.sent += 1;
      },
      buffered: () => wire.waits,
      close: () => {},
    },
    0,
  );
  const terminal = { held: false };
  page.attach(1, {
    session: 's1',
    terminal: {
      write: () => {},
      resize: () => {},
      seen: () => {},
      pause: () => {
        terminal.held = true;
      },
      resume: () => {},
      close: () => {},
    },
  });
  const large = { ...part(65_536), bytes: 'x'.repeat(Math.ceil(MAX_PART_BYTES / 3) * 4) };
  const parts = Array.from({ length: 5 }, async (_, re) => {
    const out = await page.large(() => whenRead(page, async () => large));
    page.answer({ re, ok: true, out });
  });
  for (let read = 0; read < 5; read += 1) {
    await Bun.sleep(30);
    // One is on its way, and the next one is not even read.
    expect([wire.sent, terminal.held]).toEqual([read + 1, false]);
    wire.waits = 0;
  }
  await Promise.all(parts);
});
