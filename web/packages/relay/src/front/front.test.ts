import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { type Child, handshake, startFront } from './front';

const tmp = mkdtempSync(join(tmpdir(), 'relay-front-'));
afterAll(() => rmSync(tmp, { recursive: true }));

const HOSTS = ['a.sslip.io', 'a.nip.io', '203.0.113.7'];

/** A Caddy that is refused what `refuses` names, and has a certificate for `works`. */
const make = (refuses: Readonly<Record<string, string>>, works: readonly string[] = []) => {
  const ran: string[] = [];
  const logs: string[] = [];
  const whys: string[] = [];
  const slept: number[] = [];
  const exits: ((code: number) => void)[] = [];
  let stops = 0;
  const has = new Set(works);
  const spawn = (command: readonly string[]): Child => {
    const file = readFileSync(command[3] ?? '', 'utf8');
    const host = HOSTS.find((one) => file.includes(`\n${one} {`)) ?? '';
    ran.push(host);
    const { promise, resolve } = Promise.withResolvers<number>();
    let close = () => {};
    const stderr = new ReadableStream<Uint8Array>({
      start(controller) {
        close = () => controller.close();
        const type = refuses[host];
        if (type === undefined) return;
        const error = `urn:ietf:params:acme:error:${type}`;
        const line = `${JSON.stringify({ level: 'error', msg: 'will retry', error })}\n`;
        controller.enqueue(new TextEncoder().encode(line.slice(0, 20)));
        controller.enqueue(new TextEncoder().encode(line.slice(20)));
      },
    });
    const exit = (code: number) => {
      close();
      resolve(code);
    };
    exits.push(exit);
    return {
      exited: promise,
      stderr,
      kill: () => {
        stops += 1;
        exit(0);
      },
    };
  };
  const front = (hosts: readonly string[] = HOSTS) =>
    startFront({
      hosts,
      port: 8080,
      data: '/data',
      tmp,
      acme: null,
      log: (line) => logs.push(line),
      waits: (why) => whys.push(why),
      spawn,
      sleep: async (millis) => {
        slept.push(millis);
        await Bun.sleep(1);
      },
      answers: async (host) => has.has(host),
    });
  return { front, ran, logs, whys, slept, exits, has, stopped: () => stops };
};

test('a name that is refused gives way to the next one', async () => {
  const world = make({ 'a.sslip.io': 'rateLimited', 'a.nip.io': 'dns' }, ['203.0.113.7']);
  const front = world.front();
  expect(await front.ready).toBe('203.0.113.7');
  expect(world.ran).toEqual(HOSTS);
  expect(world.whys).toHaveLength(2);
  expect(world.stopped()).toBe(2); // never two at once: they would fight for the ports
  await front.stop();
  expect(world.stopped()).toBe(3);
});

test('closed ports are the same for every name, so the others are not tried', async () => {
  const world = make({ 'a.sslip.io': 'connection' });
  const front = world.front();
  while (world.ran.length < 2) await Bun.sleep(1);
  await Bun.sleep(5);
  expect(world.ran).toEqual(['a.sslip.io', 'a.sslip.io']);
  expect(world.logs.join('\n')).toContain('no name got a certificate; a.sslip.io is tried again');
  world.has.add('a.sslip.io'); // somebody opened them
  expect(await front.ready).toBe('a.sslip.io');
  await front.stop();
});

test('a host somebody chose is never given up for another', async () => {
  const world = make({ 'a.sslip.io': 'dns' });
  const front = world.front(['a.sslip.io']);
  while (world.whys.length < 1) await Bun.sleep(1);
  await Bun.sleep(5);
  expect(world.ran).toEqual(['a.sslip.io']);
  world.has.add('a.sslip.io');
  expect(await front.ready).toBe('a.sslip.io');
  await front.stop();
});

test('Caddy is started again when it ends, slower each time, until the relay stops', async () => {
  const world = make({}, ['a.sslip.io']);
  const front = world.front();
  await front.ready;
  for (const n of [0, 1]) {
    world.exits[n]?.(1);
    while (world.ran.length < n + 2) await Bun.sleep(1);
  }
  expect(world.slept.filter((millis) => millis >= 1_000)).toEqual([1_000, 2_000]);
  await front.stop();
  await Bun.sleep(5);
  expect(world.ran).toHaveLength(3);
  expect(world.logs).toHaveLength(2);
});

test('stopping in the middle of the search ends it', async () => {
  const world = make({});
  const front = world.front();
  await Bun.sleep(3);
  await front.stop();
  await Bun.sleep(5);
  expect(world.ran).toEqual(['a.sslip.io']);
  expect(await Promise.race([front.ready, Bun.sleep(5).then(() => 'never')])).toBe('never');
});

test('a port that speaks no TLS, or is closed, has no certificate', async () => {
  const plain = Bun.listen({
    hostname: '127.0.0.1',
    port: 0,
    socket: { data: (socket) => void socket.end('HTTP/1.1 400 Bad Request\r\n\r\n') },
  });
  const { port } = plain;
  expect(await handshake('relay.example.com', port)).toBe(false);
  expect(await handshake('203.0.113.7', port)).toBe(false);
  plain.stop(true);
  expect(await handshake('relay.example.com', port)).toBe(false);
});
