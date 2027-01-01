import { Database } from 'bun:sqlite';
import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { HELP, runCommand } from './commands';
import { Store } from './store/store';
import { makeWorld } from './testing/world';

const home = mkdtempSync(join(tmpdir(), 'relay-commands-'));
afterAll(() => rmSync(home, { recursive: true }));

const SECRET = 'a secret that is long enough for this';

const make = (name: string) => {
  const data = mkdtempSync(join(home, name));
  const out: string[] = [];
  const err: string[] = [];
  const asked: string[] = [];
  const state = { answers: true };
  const command = async (...args: string[]) => {
    out.length = 0;
    err.length = 0;
    const code = await runCommand(args, {
      env: { RELAY_DATA: data, RELAY_SECRET: SECRET, PORT: '9000' },
      fetch: async (url) => {
        asked.push(url);
        if (!state.answers) throw new TypeError('ECONNREFUSED');
        return new Response('ok');
      },
      out: (line) => out.push(line),
      err: (line) => err.push(line),
      joinFile: join(data, 'join'),
      whyFile: join(data, 'why'),
      console: join(data, 'console'),
      stdin: async () => '',
    });
    return { code, out: out.join('\n'), err: err.join('\n') };
  };
  return { data, command, asked, state, database: join(data, 'relay.db') };
};

const me = { uid: 'gh:1', login: 'Ann', name: 'Ann', avatar: null };
const key = { publicKey: 'p', fingerprint: 'f', source: 'made' as const, privateKey: 's' };

test('what is not understood says what there is, and does nothing', async () => {
  const { command, database } = make('usage');
  for (const args of [
    ['fly'],
    ['remove'],
    ['backup'],
    ['setup'],
    ['members', 'ann'],
    ['remove', 'ann', 'bob'],
    [''],
  ]) {
    expect([args, await command(...args)]).toEqual([args, { code: 2, out: '', err: HELP }]);
  }
  expect(await Bun.file(database).exists()).toBe(false);
  expect(await command('help')).toEqual({ code: 0, out: HELP, err: '' });
  expect((await command()).code).toBeNull();
});

test('somebody who is no member cannot be removed, and nobody else goes', async () => {
  const { command, database } = make('unknown');
  const store = Store.open(database, SECRET);
  store.join(me, key, 86_400_000);
  store.close();
  expect(await command('remove', 'bob')).toEqual({ code: 1, out: '', err: 'bob is no member' });
  expect(await command('members')).toEqual({
    code: 0,
    out: 'Ann\tgh:1\t0 servers\tsince 1970-01-02',
    err: '',
  });
  expect((await command('remove', '@ann')).code).toBe(0);
  expect((await command('members')).out).toBe('');
});

test('of two members with one login nobody goes until it is said which', async () => {
  const { command, database } = make('twice');
  const store = Store.open(database, SECRET);
  store.join(me, key, 86_400_000);
  store.join({ ...me, uid: 'gh:22', login: 'ann' }, key, 2 * 86_400_000);
  store.close();
  expect(await command('remove', 'ann')).toEqual({
    code: 1,
    out: '',
    err: [
      'ann is the login of 2 members, so nobody was removed. Say which one:',
      'Ann\tgh:1\t0 servers\tsince 1970-01-02',
      'ann\tgh:22\t0 servers\tsince 1970-01-03',
    ].join('\n'),
  });
  expect((await command('remove', 'gh:2')).err).toBe('gh:2 is no member');
  expect((await command('remove', 'gh:22')).code).toBe(0);
  expect((await command('members')).out).toBe('Ann\tgh:1\t0 servers\tsince 1970-01-02');
});

test('a member who is removed while the relay runs loses the page and the servers', async () => {
  const { command, database } = make('running');
  await using world = await makeWorld({ store: Store.open(database, SECRET) });
  const [ann, bob] = [await world.page(1), await world.page(2)];
  const box = { host: '203.0.113.7', port: 22, user: 'root' };
  const added = await ann.ask('box.add', box);
  const kept = await bob.ask('box.add', box);
  await ann.ask('provider.set', { name: 'p', url: 'https://a.example.com', key: 'k-123456' });

  const removed = await command('remove', 'user1');
  expect(removed.code).toBe(0);
  expect(removed.out).toContain('change RELAY_PASSWORD too');
  world.relay.look(); // what the relay does by itself every second
  await ann.until(() => ann.closed !== null);
  expect(ann.closed).toEqual({ code: 4403, reason: 'removed' });
  await Bun.sleep(5);
  expect(world.ssh.at(added.id).calls.slice(-2)).toEqual([
    'distrust "ssh-ed25519 key1" true',
    'close',
  ]);
  expect(world.store.of('gh:1').providers()).toEqual([]);

  const again = await world.connect();
  const hello = { protocol: 1, token: await world.token(1) };
  expect((await again.refused('hello', hello)).code).toBe('not_member');
  await bob.ask('box.dirs', { box: kept.id });
  expect(world.ssh.at(kept.id).calls).not.toContain('close');
});

test('a backup is a store of its own, and is made again under the same name', async () => {
  const { command, database, data } = make('backup');
  const store = Store.open(database, SECRET);
  store.join(me, key, 1);
  const copy = join(data, 'copy.db');
  expect((await command('backup', copy)).code).toBe(0);
  expect((await command('backup', copy)).code).toBe(0);
  writeFileSync(join(data, 'secret'), SECRET);
  await expect(command('backup', join(data, 'secret'))).rejects.toThrow('is no copy of this relay');
  store.close();
  const restored = Store.open(copy, SECRET);
  expect(restored.of('gh:1').key()).toEqual(key);
  restored.close();
});

test('before an update and after one that did not work: what is kept, and what counts then', async () => {
  const { command, database } = make('update');
  const store = Store.open(database, SECRET);
  store.join(me, key, 1);
  expect(await command('keep')).toEqual({ code: 0, out: '', err: '' });
  // Who is taken out now would be a member again after a way back.
  expect(await command('remove', 'ann')).toMatchObject({
    code: 1,
    err: expect.stringContaining('ann is still a member: an update may still be taken back'),
  });
  expect(store.has('gh:1')).toBe(true);
  store.close();
  const newer = new Database(database);
  newer.run('PRAGMA user_version = 99');
  newer.close();
  expect(command('members')).rejects.toThrow('newer relay');
  expect((await command('back')).out).toBe('the data is as it was before the update');
  expect((await command('members')).out).toContain('Ann');
  expect((await command('back')).out).toBe('the data can stay as it is');
  await command('keep');
  expect(await Bun.file(`${database}.before`).exists()).toBe(true);
  expect(await command('forget')).toEqual({ code: 0, out: '', err: '' });
  expect(await Bun.file(`${database}.before`).exists()).toBe(false);
  expect((await command('keep', 'x')).code).toBe(2);
});

test('join gives the link, or why there is none yet', async () => {
  const { command, data } = make('join');
  expect(await command('join')).toEqual({ code: 1, out: '', err: 'the relay is starting' });
  writeFileSync(join(data, 'why'), 'no certificate for x\n');
  expect((await command('join')).err).toBe('no certificate for x');
  writeFileSync(join(data, 'join'), 'https://h/deck#/join/x~pw\n');
  expect(await command('join')).toEqual({ code: 0, out: 'https://h/deck#/join/x~pw', err: '' });
});

test('health is whether the running one answers', async () => {
  const { command, asked, state } = make('health');
  expect((await command('health')).code).toBe(0);
  expect(asked).toEqual(['http://127.0.0.1:9000/healthz']);
  state.answers = false;
  expect((await command('health')).code).toBe(1);
});
