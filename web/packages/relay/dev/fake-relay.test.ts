// The scripted worlds answer every request the page can make, so a UI seat never waits for one.
import { afterEach, expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import type { Snapshot } from '@web/protocol';
import { TestPage } from '../src/testing/world';
import { type FakeOptions, startFake } from './fake-relay';
import { scriptedFiles } from './files';
import { Lol } from './lol';
import { lolTerminal, shellTerminal } from './shell';

let relay: ReturnType<typeof startFake> | null = null;
afterEach(async () => {
  await relay?.stop();
  relay = null;
});

const connect = async (port: number) => {
  const socket = new WebSocket(`ws://127.0.0.1:${port}/ws`);
  await new Promise((resolve) => socket.addEventListener('open', resolve));
  return new TestPage(socket);
};

const open = async (options: Partial<FakeOptions> = {}) => {
  relay = startFake({ port: 0, scenario: 'busy', join: false, pace: 0, ...options });
  const page = await connect(relay.port);
  const hello = () => page.ask('hello', { protocol: 1, token: 'any' });
  return { page, hello, port: relay.port };
};

const byState = ({ sessions }: Snapshot, state: string) => {
  const found = sessions.find((session) => session.state === state);
  if (found === undefined) throw new TypeError(`no session is ${state}`);
  return found;
};

test('nobody has joined: the password is lol', async () => {
  const { page, port } = await open({ join: true, scenario: 'empty' });
  expect((await page.refused('hello', { protocol: 1, token: 'x' })).code).toBe('not_member');
  const again = await connect(port); // a socket gets one hello
  const world = await again.ask('hello', { protocol: 1, token: 'x', password: 'lol' });
  expect([world.boxes, world.sessions, world.providers]).toEqual([[], [], []]);
});

test('trouble has one of each', async () => {
  const { page, hello } = await open({ scenario: 'trouble' });
  const world = await hello();
  expect(world.boxes.map(({ state }) => state)).toEqual([
    'online',
    'offline',
    'refused',
    'refused',
    'online',
  ]);
  const [full, , , , failed] = world.boxes;
  expect(full?.care.alerts[0]).toMatchObject({ kind: 'disk', level: 'bad', value: 91 });
  expect(failed?.setup.some((step) => step.state === 'failed')).toBe(true);
  expect(byState(world, 'blocked')).toMatchObject({ unseen: true });
  const ended = byState(world, 'ended');
  expect((await page.refused('session.say', { session: ended.id, text: 'x' })).code).toBe(
    'invalid',
  );
  expect((await page.ask('session.resume', { session: ended.id })).state).toBe('starting');
  const box = full?.id ?? '';
  const junk = await page.ask('box.reclaim', { box });
  await page.ask('box.clean', { box, ids: junk.map(({ id }) => id) });
  await page.until(() => page.of('box').at(-1)?.box.care.lastClean !== undefined);
  const offline = world.boxes[1]?.id ?? '';
  expect((await page.refused('box.dirs', { box: offline })).code).toBe('offline');
  expect((await page.refused('files.list', { box: offline, dir: '/w' })).code).toBe('offline');
  await page.ask('box.reconnect', { box: offline });
  await page.until(() => page.of('box').some(({ box: one }) => one.state === 'connecting'));
  await page.until(() => page.of('box').at(-1)?.box.state === 'offline');
});

test('a server that was reinstalled is accepted, then wants a password once', async () => {
  const { page, hello } = await open({ scenario: 'trouble' });
  const changed = (await hello()).boxes.find(({ why }) => why?.code === 'host_key_changed');
  const [box, seen] = [changed?.id ?? '', changed?.why?.seen ?? ''];
  const now = () => page.of('box').findLast((push) => push.box.id === box)?.box;
  const again = async (given: object) => {
    page.pushes.length = 0;
    await page.ask('box.reconnect', { box, ...given });
    await page.until(() => !['connecting', undefined].includes(now()?.state));
    return now()?.why?.code;
  };
  expect(await again({})).toBe('host_key_changed');
  expect(await again({ password: 'pw' })).toBe('host_key_changed'); // never sent to a stranger
  expect(await again({ accept: 'SHA256:another' })).toBe('host_key_changed');
  expect(await again({ accept: seen })).toBe('refused');
  expect(await again({ password: 'pw' })).toBeUndefined();
  await page.until(() => now()?.state === 'online');
});

test('busy: every state, a run in its middle, a question that is answered', async () => {
  const { page, hello } = await open();
  const world = await hello();
  expect(world.boxes).toHaveLength(9);
  expect(new Set(world.sessions.map(({ state }) => state))).toEqual(
    new Set(['working', 'asking', 'queued', 'idle', 'done', 'parked', 'paused', 'stopped']),
  );
  const long = world.sessions[0]?.id ?? '';
  const { from, todo } = await page.ask('session.open', { session: long });
  expect(from).toBeGreaterThan(0);
  expect(todo.length).toBeGreaterThan(10);
  const earlier = await page.ask('session.earlier', { session: long, before: from });
  expect(earlier.events.length).toBeGreaterThan(0);

  const queued = byState(world, 'queued');
  expect((await page.refused('session.say', { session: queued.id, text: 'x' })).code).toBe(
    'invalid',
  );
  expect((await page.ask('session.resume', { session: queued.id })).state).toBe('starting');

  const asking = byState(world, 'asking');
  await page.ask('session.open', { session: asking.id });
  await page.ask('session.seen', { session: asking.id });
  await page.ask('session.answer', { session: asking.id, picks: [1, 0] });
  await page.until(() =>
    page.of('events').some(({ events }) => events.some((event) => event.t === 'answered')),
  );
  expect((await page.refused('session.answer', { session: asking.id, picks: [0] })).code).toBe(
    'invalid',
  );
  await page.until(() => page.of('session').some(({ session }) => session.state === 'done'));
});

test('busy is never quiet: four runs that start anew, each of its own kind', async () => {
  const { page, hello } = await open({ pace: 1 });
  const world = await hello();
  const working = world.sessions.filter(({ state }) => state === 'working');
  const near = (percent: number | null, goal: number) => Math.abs((percent ?? 0) - goal) <= 8;
  expect(working.map(({ eta }) => eta !== null)).toEqual([true, false, true, true]);
  const percents = working.map(({ percent }) => percent);
  expect([percents, [55, 25, 30, 90].every((goal, n) => near(percents[n] ?? null, goal))]).toEqual([
    percents,
    true,
  ]);
  page.socket.close();

  const lol = new Lol('/w', () => {}, 0);
  const run = { goal: 'x', rounds: 1, until: 0.9, forever: true, grows: true };
  lol.past(run);
  const lists = () => lol.journal.events.flatMap((e) => (e.t === 'todo' ? [e.items.length] : []));
  while (lists().length < 7) await Bun.sleep(5);
  lol.stop();
  expect(lists().slice(0, 7)).toEqual([3, 4, 4, 4, 4, 3, 4]);
});

test('a run is started, stopped, talked to, cleared and closed', async () => {
  const { page, hello } = await open();
  const { boxes } = await hello();
  const box = boxes[7]?.id ?? '';
  const [dir] = await page.ask('box.dirs', { box });
  const start = { box, dir: dir?.path ?? '', kind: 'lol' as const };
  const { id: session } = await page.ask('session.start', { ...start, line: '/goal sell more' });
  const state = (name: string) =>
    page.until(() =>
      page.of('session').some((p) => p.session.id === session && p.session.state === name),
    );
  await state('asking');
  await page.ask('session.say', { session, text: 'the first one' });
  await state('done');
  page.pushes.length = 0;
  await page.ask('session.say', { session, text: 'thanks' });
  await state('idle');
  await page.ask('session.reset', { session });
  page.pushes.length = 0;
  await page.ask('session.say', { session, text: '/goal more' });
  await state('working');
  await page.ask('session.esc', { session });
  await state('paused');
  await page.ask('session.close', { session });
  await page.until(() => page.of('session.gone').length === 1);
  const idle = await page.ask('session.start', start);
  await page.until(() =>
    page.of('session').some((p) => p.session.id === idle.id && p.session.state === 'idle'),
  );
  // A third one on a server that takes two waits.
  for (const n of [1, 2]) await page.ask('session.start', { ...start, line: `/goal ${n}` });
  expect((await page.ask('session.start', { ...start, line: '/goal 3' })).state).toBe('queued');
});

test('terminals: a shell that answers, and the screen of a lol', async () => {
  const { page, hello } = await open();
  const world = await hello();
  const shell = world.sessions.find(({ kind, external }) => kind === 'shell' && !external);
  const session = shell?.id ?? '';
  const { term } = await page.ask('term.open', { session, cols: 80, rows: 24 });
  await page.ask('term.size', { term, cols: 100, rows: 30 });
  for (const line of [
    'help',
    'check',
    'ls',
    'colors',
    'git',
    'size',
    'echo a b',
    'clear',
    'nope',
    '',
    'flood',
  ]) {
    page.type(term, `${line}x\u007f\r`);
  }
  page.type(term, 'half\u001b[A\u0003');
  await page.until(() => page.terms.get(term)?.includes('^C') === true);
  const said = page.terms.get(term) ?? '';
  expect(said).toContain('100x30');
  expect(said).toContain('nope: command not found');
  expect(said).toContain('/src/receipt.tsx:8:30)');
  expect((await page.refused('session.open', { session })).code).toBe('invalid');
  page.type(term, 'exit\r');
  await page.until(() => page.of('term.end').length === 1);
  expect(page.of('term.end')).toEqual([{ t: 'term.end', term, code: 0 }]);
  await page.until(() => page.of('session.gone').length === 1);

  const lol = byState(world, 'done');
  const screen = await page.ask('term.open', { session: lol.id, cols: 80, rows: 24 });
  await page.until(() => page.terms.get(screen.term)?.includes('priceOf') === true);
  page.type(screen.term, 'and now?\r');
  await page.until(() => page.terms.get(screen.term)?.includes('You wrote') === true);
  await page.ask('term.close', { term: screen.term });
  const external = world.sessions.find((one) => one.external)?.id ?? '';
  await page.ask('session.close', { session: external });
  await page.until(() => page.of('session.gone').some((each) => each.session === external));
});

test('a shell moves, runs what is in front, is split, and ends with a code', async () => {
  const { page, hello } = await open();
  const world = await hello();
  const shells = world.sessions.filter(({ kind, external }) => kind === 'shell' && !external);
  expect(new Set(shells.map(({ name }) => name)).size).toBe(shells.length); // told apart by it
  const [first] = shells;
  const session = first?.id ?? '';
  const now = () => page.of('session').findLast((push) => push.session.id === session)?.session;
  const { term } = await page.ask('term.open', { session, cols: 80, rows: 24 });
  page.type(term, 'cd src/web\r');
  await page.until(() => now()?.name === 'acme/api/src/web');
  await page.until(() => page.terms.get(term)?.includes('~/workspace/acme/api/src/web') === true);
  const start = { box: first?.box ?? '', dir: '~', kind: 'shell' as const };
  const split = await page.ask('session.start', { ...start, like: session });
  expect(split).toMatchObject({ dir: now()?.dir ?? '', runs: null, beside: null });
  page.type(term, 'cd ../..\rcd\r');
  await page.until(() => now()?.name === '~');
  page.type(term, 'htop\r');
  await page.until(() => now()?.runs === 'htop');
  page.type(term, 'q');
  await page.until(() => now()?.runs === null);
  page.type(term, 'exit 3\r');
  await page.until(() => page.of('term.end').length === 1);
  expect(page.of('term.end').at(-1)).toMatchObject({ term, code: 3 });

  const other = await page.ask('term.open', { session: split.id, cols: 80, rows: 24 });
  page.type(other.term, 'kill\r');
  await page.until(() => page.of('term.end').length === 2);
  expect(page.of('term.end').at(-1)).toMatchObject({ term: other.term, code: 137 });

  const third = await page.ask('session.start', start);
  const last = await page.ask('term.open', { session: third.id, cols: 80, rows: 24 });
  page.type(last.term, 'x\u0004\u007f\u0004'); // only on an empty line
  await page.until(() => page.of('term.end').length === 3);
  expect(page.of('term.end').at(-1)).toMatchObject({ term: last.term, code: 0 });
  const { recent } = page.of('box').findLast((push) => push.box.id === start.box)?.box ?? {};
  expect(recent?.map(({ name }) => name)).toEqual(['~', 'acme/api', 'acme/gateway']);
});

test('servers: added through every step, refused, silent, signed in to GitHub', async () => {
  const { page, hello } = await open({ scenario: 'empty' });
  await hello();
  const now = (id: string) => page.of('box').findLast(({ box }) => box.id === id)?.box;
  const add = async (host: string, more = {}) => {
    const box = await page.ask('box.add', { host, port: 22, user: 'root', ...more });
    await page.until(() => now(box.id)?.why !== undefined);
    const { isFirst, seen = '' } = now(box.id)?.why ?? {};
    if (isFirst) await page.ask('box.reconnect', { box: box.id, accept: seen });
    return box;
  };
  const good = await add('203.0.113.9');
  await page.until(() => now(good.id)?.state === 'online');
  expect(
    now(good.id)
      ?.setup.map(({ state }) => state)
      .join(' '),
  ).toBe('done done done done done skipped done');
  expect(now(good.id)?.facts?.gh).toBeNull();
  page.pushes.length = 0;
  expect(await page.ask('box.github', { box: good.id })).toMatchObject({ code: 'WDJB-MJHT' });
  await page.until(() => page.of('box').length > 0);
  const waiting = page.of('box')[0]?.box.setup.find(({ id }) => id === 'github');
  expect(waiting).toEqual({ id: 'github', state: 'doing', detail: 'WDJB-MJHT' });
  await page.until(() => now(good.id)?.setup.every(({ state }) => state === 'done') === true);
  expect(now(good.id)?.facts?.gh).toBe('octo-dev');
  // The next one is signed in with the sign-in of this one.
  const second = await add('203.0.113.10');
  await page.until(() => now(second.id)?.state === 'online');
  expect(now(second.id)?.setup.every(({ state }) => state === 'done')).toBe(true);
  await page.ask('box.watch', { boxes: [good.id] });
  await page.until(() => page.of('vitals').length > 0);
  await page.ask('box.edit', { box: good.id, name: 'new' });
  await page.ask('box.setup', { box: good.id });
  expect(await page.ask('box.clone', { box: good.id, repo: 'acme/new' })).toMatchObject({
    name: 'acme/new',
  });
  expect((await page.refused('box.clone', { box: good.id, repo: 'nobody/x' })).code).toBe(
    'clone_failed',
  );
  const refused = await add('refused.example.com');
  await page.until(() => now(refused.id)?.why?.code === 'refused');
  const silent = await add('offline.example.com');
  await page.until(() => now(silent.id)?.why?.code === 'offline');
  await page.ask('box.remove', { box: silent.id });
  const withPassword = await add('refused.example.com', { port: 23, password: 'pw' });
  await page.until(() => now(withPassword.id)?.state === 'setup');
});

test('providers and keys answer as real ones would', async () => {
  const { page, hello } = await open();
  await hello();
  const set = (input: object) => page.refused('provider.set', { name: 'x', ...input });
  expect((await set({ url: 'a.example.com', key: 'bad' })).code).toBe('key_refused');
  expect((await set({ url: 'down.example.com', key: 'k' })).code).toBe('unreachable');
  expect((await set({ url: 'a.example.com', key: 'good' })).code).toBe('ok');
  expect((await page.ask('provider.models', {})).length).toBe(18);
  expect((await page.refused('provider.connect', { url: 'a.example.com' })).code).toBe(
    'no_sign_in',
  );
  await page.ask('provider.connect', { url: 'router9.example.com' });
  await page.until(() => page.of('provider').some(({ provider }) => provider.name === 'router9'));
  expect((await page.refused('key.set', { privateKey: 'x' })).code).toBe('invalid');
  const own = `-----${'BEGIN'} OPENSSH PRIVATE KEY-----`; // in parts: it is no key of anybody
  expect((await page.ask('key.set', { privateKey: own })).source).toBe('brought');
  expect((await page.ask('key.make', {})).source).toBe('made');
});

test('files: a small repo in each folder, and a save that meets another one', async () => {
  const { page, hello } = await open();
  const world = await hello();
  const box = world.boxes.find(({ state }) => state === 'online')?.id ?? '';
  const dir = '/home/me/workspace/acme/api';
  const { entries } = await page.ask('files.list', { box, dir });
  expect(entries.map(({ name }) => name).join(' ')).toBe(
    '.github assets bin db docs src tests Dockerfile README.md package.json',
  );
  const { files } = await page.ask('files.changed', { box, dir: `${dir}/src` });
  const path = `${dir}/src/change.ts`;
  expect(files.find(({ name }) => name === 'src/refund.ts')?.state).toBe('changed');
  expect(files.find((file) => file.path === path)?.state).toBe('new');
  const asked = { box, dir, branch: 'feat/refund-reasons' };
  expect(await page.ask('repo.pr', asked)).toMatchObject({ number: 45, state: 'open' });
  const { stamp } = await page.ask('files.read', { box, path });
  await page.ask('files.write', { box, path, text: 'mine', stamp });
  expect((await page.ask('files.read', { box, path })).text).toBe('mine');
  const late = { box, path, text: 'late', stamp };
  expect((await page.refused('files.write', late)).code).toBe('changed');
  expect((await page.refused('files.read', { box, path: `${dir}/none` })).code).toBe('not_found');
  // What its `check` prints is found, from a folder of it as well, and by name.
  const paths = ['src/refund.ts', './receipt.tsx', '~/workspace/acme/api/db', 'src/invoice.ts'];
  expect(await page.ask('files.find', { box, dirs: [`${dir}/src`], paths })).toEqual([
    { path: `${dir}/src/refund.ts`, kind: 'file', root: dir },
    { path: `${dir}/src/receipt.tsx`, kind: 'file', root: dir },
    { path: `${dir}/db`, kind: 'dir', root: `${dir}/db` },
    null,
  ]);
  const png = { box, path: `${dir}/assets/hills.png`, at: 1, length: 3 };
  expect(atob((await page.ask('files.bytes', png)).bytes)).toBe('PNG');
  const { names, more } = await page.ask('files.names', { box, dir: `${dir}/src` });
  expect([names.includes('refund.ts'), names.includes('README.md'), more]).toEqual([
    ...[true, false, false],
  ]);
});

test('of two saves at the same time one is refused', async () => {
  const files = scriptedFiles(() => {}, '/home/me');
  const path = '/home/me/workspace/acme/api/src/change.ts';
  const { stamp } = await files.read(path);
  const saves = await Promise.allSettled(
    ['one', 'two'].map((text) => files.write(path, text, stamp)),
  );
  expect(saves.map(({ status }) => status)).toEqual(['fulfilled', 'rejected']);
  expect((await files.read(path)).text).toBe('one');
});

test('a file goes up in parts', async () => {
  const { page, hello, port } = await open();
  allowHost(`127.0.0.1:${port}`);
  const session = (await hello()).sessions[0]?.id ?? '';
  const send = async (query: string, body: string) => {
    const url = `http://127.0.0.1:${port}/upload?session=${session}&name=a%20b.png&size=4&${query}`;
    const headers = { authorization: 'Bearer any', origin: 'http://localhost:4400' };
    const response = await fetch(url, { method: 'POST', headers, body });
    expect(response.headers.get('access-control-allow-origin')).toBe('http://localhost:4400');
    return response.json();
  };
  const { id } = await send('at=0', 'ab');
  expect(await send(`at=2&id=${id}`, 'cd')).toEqual({ id, at: 4, path: 'tmp/uploads/a-b.png' });
  expect((await send('at=x', '')).error.code).toBe('invalid');
  page.socket.close();
});

test('a scripted stream keeps what it has to say while it is held', () => {
  const lol = new Lol('/w', () => {}, 0);
  lol.past({ goal: 'x', rounds: 1, until: 'done' });
  const seen: number[] = [];
  const follow = lol.journal.follow(0, { events: (from) => seen.push(from) });
  follow.pause();
  lol.journal.add({ t: 'notice', text: 'one' });
  expect(seen).toEqual([]);
  follow.resume();
  expect(seen[0]).toBe(0);
  const count = seen.length;
  follow.close();
  lol.journal.add({ t: 'notice', text: 'two' });
  expect(seen).toHaveLength(count);
  expect(lol.journal.follow(lol.journal.size, { events: () => {} }).from).toBe(lol.journal.size);

  const said: string[] = [];
  const sink = {
    data: (bytes: Uint8Array) => said.push(new TextDecoder().decode(bytes)),
    end: () => said.push('end'),
  };
  const shell = shellTerminal(sink, {
    ...{ host: 'box', home: '/w', dir: '/w', cols: 80, rows: 24 },
    later: () => {},
    now: () => {},
    exited: () => {},
  });
  shell.pause();
  const before = said.length;
  shell.write(new TextEncoder().encode('echo held\r'));
  expect(said).toHaveLength(before);
  shell.resume();
  expect(said.join('')).toContain('held');
  shell.close();
  shell.write(new TextEncoder().encode('x'));
  const screen = lolTerminal(lol, sink);
  screen.pause();
  screen.resume();
  screen.resize(1, 1);
  screen.close();
  expect(said).not.toContain('end');
});
