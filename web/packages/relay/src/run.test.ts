import { afterAll, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { FrontOptions } from './front/front';
import { type RunParts, run } from './run';

const home = mkdtempSync(join(tmpdir(), 'relay-run-'));
afterAll(() => rmSync(home, { recursive: true }));

const make = (name: string, config: Partial<RunParts['config']> = {}) => {
  const data = mkdtempSync(join(home, name));
  const did: string[] = [];
  const host = Promise.withResolvers<string>();
  let front: FrontOptions | null = null;
  let isOnTrial = (): boolean => false;
  const parts: RunParts = {
    config: {
      origin: null,
      tls: true,
      port: 8080,
      hub: 'https://hub.example.com',
      name: null,
      data,
      proxies: 1,
      lan: true,
      acme: null,
      password: 'pw',
      secret: 's',
      version: 'v',
      ...config,
    },
    openRelay: (origin, isIt) => {
      isOnTrial = isIt;
      did.push(`relay ${origin}`);
      return {
        port: 1,
        sweep: () => {},
        look: () => {},
        stop: async () => void did.push('relay stops'),
      };
    },
    startFront: (options) => {
      front = options;
      did.push(`front ${options.hosts.join(' ')}`);
      return { ready: host.promise, stop: async () => void did.push('front stops') };
    },
    fetch: async () => new Response('203.0.113.7'),
    tmp: data,
    joinFile: join(data, 'join'),
    whyFile: join(data, 'why'),
    log: () => {},
  };
  const link = () => (existsSync(parts.joinFile) ? readFileSync(parts.joinFile, 'utf8') : null);
  return { parts, did, host, link, front: () => front, trial: () => isOnTrial() };
};

const ALL = '203-0-113-7.sslip.io 203-0-113-7.nip.io 203.0.113.7';

test('without a certificate there is no link, only the reason', async () => {
  const { parts, did, host, link, front } = make('first');
  writeFileSync(parts.joinFile, 'the link of the container before');
  const running = await run(parts);
  expect(did).toEqual([`front ${ALL}`]); // the tokens name its address, so that comes first
  expect(link()).toBeNull();
  front()?.waits('no certificate for x');
  expect(readFileSync(parts.whyFile, 'utf8')).toBe('no certificate for x\n');
  host.resolve('203-0-113-7.nip.io');
  await running.ready;
  expect(did.at(-1)).toBe('relay https://203-0-113-7.nip.io');
  expect(link()).toBe('https://hub.example.com/deck#/join/203-0-113-7.nip.io~pw\n');
  await running.stop();
  expect(did.slice(-2)).toEqual(['relay stops', 'front stops']);

  // Started again it has its address, and serves its members before the certificate is looked at.
  did.length = 0;
  await (await run(parts)).stop();
  expect(did.slice(0, 2)).toEqual(['relay https://203-0-113-7.nip.io', 'front 203-0-113-7.nip.io']);
});

test('behind an ingress there is no front at all', async () => {
  const { parts, did, link } = make('ingress', { tls: false, origin: 'https://r.example.com' });
  const running = await run(parts);
  await running.ready;
  expect(did).toEqual(['relay https://r.example.com']);
  expect(link()).toContain('/join/r.example.com~pw');
  await running.stop();
  expect(did).toEqual(['relay https://r.example.com', 'relay stops']);
});

test('a certificate that comes while it stops opens nothing', async () => {
  const { parts, did, host, link } = make('late');
  const running = await run(parts);
  const stopped = running.stop();
  host.resolve('203.0.113.7');
  await Promise.all([stopped, running.ready]);
  expect(did).toEqual([`front ${ALL}`, 'front stops']);
  expect(link()).toBeNull();
});

test('nobody gets in while the update may be taken back, and the copy of the next one is not touched', async () => {
  const { parts, trial } = make('trial', { tls: false, origin: 'https://r.example.com' });
  const kept = join(parts.config.data, 'relay.db.before');
  writeFileSync(kept, 'the data before this update');
  const running = await run({ ...parts, provenMs: 150 });
  expect(trial()).toBe(true);
  // relay.sh is content with it, and is run again soon after, for the next version.
  rmSync(kept);
  expect(trial()).toBe(false);
  writeFileSync(kept, 'the data before the next update');
  expect(trial()).toBe(false);
  await Bun.sleep(250);
  expect(readFileSync(kept, 'utf8')).toBe('the data before the next update');
  await running.stop();

  // Where no update has started it, it is open, whatever comes.
  rmSync(kept);
  const plain = await run({ ...parts, provenMs: 10 });
  expect(trial()).toBe(false);
  writeFileSync(kept, 'the data before an update');
  await Bun.sleep(40);
  expect([trial(), existsSync(kept)]).toEqual([false, true]);
  await plain.stop();
});

test('the copy an update has made is the way back until this relay has run for a while, not longer', async () => {
  const { parts } = make('kept', { tls: false, origin: 'https://r.example.com' });
  const kept = join(parts.config.data, 'relay.db.before');
  writeFileSync(kept, 'the data before an update');
  // It has its link, and falls over soon after, again and again.
  for (let start = 0; start < 3; start += 1) {
    const running = await run({ ...parts, provenMs: 40 });
    await running.ready;
    await running.stop();
  }
  await Bun.sleep(60);
  expect(existsSync(kept)).toBe(true);
  const running = await run({ ...parts, provenMs: 10 });
  while (existsSync(kept)) await Bun.sleep(5);
  await running.stop();
});
