// A phone that does not read, on a real socket: the relay must not hold for it what it cannot take.
import { expect, test } from 'bun:test';
import type { Socket } from 'bun';
import { vitals } from './testing/host';
import { HUB } from './testing/hub';
import { makeWorld, PASSWORD } from './testing/world';

/** A text frame as a client sends it, with a mask of zeros. */
const frame = (value: unknown): Uint8Array => {
  const body = new TextEncoder().encode(JSON.stringify(value));
  const head =
    body.length < 126
      ? [0x81, 0x80 | body.length]
      : [0x81, 0x80 | 126, body.length >> 8, body.length & 255];
  return new Uint8Array([...head, 0, 0, 0, 0, ...body]);
};

const connect = async (url: string) => {
  const [hostname = '', port] = url.split(':');
  const state = { bytes: 0, text: '', closed: false };
  const { promise, resolve } = Promise.withResolvers<void>();
  const socket: Socket = await Bun.connect({
    hostname,
    port: Number(port),
    socket: {
      data(_socket, data) {
        state.bytes += data.length;
        if (state.text.length < 100_000) state.text += data.toString('latin1');
        if (state.text.includes('101')) resolve();
      },
      close() {
        state.closed = true;
      },
    },
  });
  socket.write(
    `GET /ws HTTP/1.1\r\nHost: x\r\nOrigin: ${HUB}\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n`,
  );
  await promise;
  return { socket, state };
};

const until = async (check: () => boolean): Promise<void> => {
  while (!check()) await Bun.sleep(5);
};

test('a stream is held while the page does not read, and goes on where it stopped', async () => {
  await using world = await makeWorld();
  const { socket, state } = await connect(world.url);
  const hello = { id: 1, t: 'hello', protocol: 1, token: await world.token(1), password: PASSWORD };
  socket.write(frame(hello));
  await until(() => state.text.includes('"re":1'));
  socket.write(frame({ id: 2, t: 'box.add', host: '203.0.113.7', port: 22, user: 'root' }));
  await until(() => world.ssh.hosts.length === 1);
  const host = world.ssh.hosts[0];
  if (host === undefined) return expect.unreachable();
  const session = host.tell(1, 'working').id;
  socket.write(frame({ id: 3, t: 'session.open', session }));
  socket.write(frame({ id: 4, t: 'term.open', session, cols: 80, rows: 24 }));
  await until(() => state.text.includes('"re":4'));
  const [follow, terminal] = [host.follows[0], host.terms[0]];

  socket.pause();
  const block = crypto.getRandomValues(new Uint8Array(64 * 1024)); // deflate takes nothing off it
  let sent = 0;
  while (terminal?.held === false && sent < 64) {
    terminal.sink.data(block);
    sent += 1;
    await Bun.sleep(0);
  }
  expect(terminal?.held).toBe(true);
  expect(follow?.held).toBe(true);
  const before = process.memoryUsage().heapUsed;
  for (let at = 0; at < 20_000; at += 1) host.events.vitals(vitals(at));
  expect(process.memoryUsage().heapUsed - before).toBeLessThan(64 * 1024 * 1024);

  state.text = '';
  socket.resume();
  await until(() => terminal?.held === false && follow?.held === false);
  await until(() => state.text.includes('19999') || state.bytes > sent * block.length);
  socket.end();
  await until(() => terminal?.closed === true && follow?.closed === true);
}, 120_000);

test('of a member whose pages do not read one is let go, with all that waited for it', async () => {
  await using world = await makeWorld();
  const page = await world.page(1);
  const { id } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const host = world.ssh.at(id);
  const session = host.tell(1, 'working').id;
  const token = await world.token(1);
  const slow = async (nth: number) => {
    const { socket, state } = await connect(world.url);
    socket.write(frame({ id: 1, t: 'hello', protocol: 1, token }));
    await until(() => state.text.includes('"re":1'));
    socket.write(frame({ id: 2, t: 'term.open', session, cols: 80, rows: 24 }));
    await until(() => state.text.includes('"re":2'));
    socket.pause();
    return { socket, state, terminal: host.terms[nth] };
  };
  const all = [await slow(0), await slow(1), await slow(2)];
  // A server that sends on although it is held.
  const block = crypto.getRandomValues(new Uint8Array(64 * 1024));
  const flood = async (terminal: (typeof all)[number]['terminal'], megabytes: number) => {
    for (let sent = 0; sent < megabytes * 16; sent += 1) terminal?.sink.data(block);
    await Bun.sleep(0);
  };
  await flood(all[0]?.terminal, 14);
  await flood(all[1]?.terminal, 15);
  expect(world.logs.filter((line) => line.includes('behind'))).toEqual([]);
  await flood(all[2]?.terminal, 14);
  expect(world.logs.filter((line) => line.includes('behind'))).toHaveLength(1);
  expect(all.map(({ terminal }) => terminal?.closed)).toEqual([false, true, false]);

  const { socket, state } = all[1] ?? expect.unreachable();
  state.bytes = 0;
  socket.resume();
  await until(() => state.closed);
  expect(state.bytes).toBeLessThan(12 * 1024 * 1024); // what the network had, and not the rest
  await page.ask('session.leave', { session });
  for (const one of all) one.socket.end();
}, 120_000);
