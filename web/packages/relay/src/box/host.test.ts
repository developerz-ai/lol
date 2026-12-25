import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { LinkEvent, StepId } from '@web/protocol';
import { furnish, keyPair, startHost, type TestHost } from './testing/host';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(30_000);
afterAll(closeLeft);

const step = ({ host }: TestHost, id: StepId) => host.box().setup.find((each) => each.id === id);
const online = (it: TestHost) => it.until(() => it.host.box().state === 'online');

test('a refused key stops there, and a password then brings the key', async () => {
  await using sshd = await startSshd({ methods: ['publickey', 'password'], password: 'right' });
  await furnish(sshd);
  // authorized_keys is what this server goes by.
  const accept = async () => {
    for (const line of ((await sshd.read('.ssh/authorized_keys')) ?? '').split('\n')) {
      if (line !== '') sshd.accept.add(line);
    }
  };
  await using it = startHost(sshd);
  it.host.open();
  await it.until(() => it.host.box().state === 'refused');
  expect(it.host.box().why?.code).toBe('refused_key');
  expect(step(it, 'connect')?.state).toBe('failed');
  await expect(it.host.dirs()).rejects.toThrow('not connected');

  it.host.open({ password: 'wrong' });
  await it.until(() => it.host.box().why?.code === 'bad_box_password');

  // This server reads the file at each sign-in; here that is by hand, right after it was written.
  const write = sshd.ends('.ssh/authorized_keys', `${it.key.publicKey}\n`).then(accept);
  it.host.open({ password: 'right' });
  await write;
  await it.until(() => ['online', 'refused'].includes(it.host.box().state));
  if (it.host.box().state === 'refused') {
    // The key was tried before the file was read: then it says that the server still refuses it.
    expect(it.host.box().why?.message).toContain('still refuses it');
    it.host.open();
    await online(it);
  }
  expect(it.host.box().why).toBeUndefined();
  // No page ever sees one state with the step or the reason of another.
  for (const box of it.boxes) {
    const failed = box.setup[0]?.state === 'failed';
    expect([failed, box.why !== undefined]).toEqual(Array(2).fill(box.state === 'refused'));
  }
  expect([...it.kept.values()].join()).not.toContain('right');
});

test('a new box is set up step by step, and a second time nothing is done again', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.providers = [
    { name: 'openrouter', url: 'https://openrouter.ai/api/v1', key: 'k-1', sort: 'price' },
  ];
  it.token = 'token-of-another-box';
  it.host.open();
  await online(it);
  expect(it.boxes.some((box) => box.state === 'setup')).toBe(true);
  expect(it.host.box().setup.map(({ id, state }) => `${id} ${state}`)).toEqual([
    'connect done',
    expect.stringMatching(/^system (done|skipped)$/),
    expect.stringMatching(/^memory (done|skipped)$/),
    'lol done',
    'providers done',
    'github done',
    'workspace done',
  ]);
  expect(step(it, 'lol')?.detail).toBe('lol 9.9.9');
  expect(step(it, 'github')?.detail).toBe('Signed in as octo');
  expect(it.host.box().facts).toMatchObject({ lol: '9.9.9', gh: 'octo', sudo: false });
  expect(await sshd.read('gh-token')).toBe('token-of-another-box\n');
  expect(await sshd.shell('git config --global user.email')).toBe(
    '42+octo@users.noreply.github.com\n',
  );
  expect(await sshd.read('.lol/config.toml')).toContain('sort = "price"');
  expect(await it.host.githubToken()).toBe('token-of-another-box');
  await it.until(() => it.vitals > 0);
  expect(it.host.box().vitals?.mem.total).toBeGreaterThan(0);

  // The relay starts anew: it knows the box, and only looks whether the providers are right.
  await it.host.close();
  await using again = startHost(sshd, { kept: it.kept });
  again.key = it.key;
  expect(again.host.box().facts?.lol).toBe('9.9.9');
  again.host.open();
  await online(again);
  expect(again.boxes.some((box) => box.state === 'setup')).toBe(false);
  await again.until(() => step(again, 'providers')?.detail === 'No provider yet');
  expect(await sshd.read('installs')).toBe('installed\n');
  expect((await sshd.read('.lol/config.toml'))?.trim()).toBe('');

  again.providers = [{ name: 'a', url: 'https://a.example.com', key: null, sort: null }];
  again.host.syncProviders();
  await again.until(() => step(again, 'providers')?.detail === 'a');
  await sshd.write('lol-new', '10.0.0');
  again.host.setup();
  await again.until(() => step(again, 'lol')?.detail === 'lol 9.9.9 → 10.0.0');
});

test('without sudo, tmux or gh it says what is missing and goes on', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  // Only what every system has, and of that no tmux, rg and gh.
  await sshd.shell(`mkdir only && ln -s /usr/bin/* only/
    rm -f only/tmux only/gh only/rg only/sudo bin/gh`);
  sshd.env.PATH = `${sshd.home}/bin:${sshd.home}/only`;
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  expect(step(it, 'system')?.state).toBe('skipped');
  expect(step(it, 'system')?.detail).toMatch(/Missing: tmux .*rg.* By hand: /);
  expect(step(it, 'github')).toMatchObject({ state: 'skipped', detail: 'gh is not installed' });
  expect(step(it, 'lol')?.state).toBe('done');
  await expect(it.host.start({ dir: '~', kind: 'lol' })).rejects.toThrow('no tmux');
});

test('a lol that is too old starts nothing, and is tried again until the new one is out', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await sshd.write('lol-version', '1.9.0');
  await using it = startHost(sshd, { lolAgainMs: 50 });
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  expect(step(it, 'lol')?.state).toBe('failed');
  expect(step(it, 'lol')?.detail).toContain('lol 1.9.0 is too old');
  expect(step(it, 'lol')?.detail).toContain('tries again by itself');
  await expect(it.host.start({ dir: '~', kind: 'lol' })).rejects.toThrow('too old');
  expect((await it.host.start({ dir: '~', kind: 'shell' })).state).toBe('idle');
  await sshd.write('lol-new', '1.10.0');
  await it.until(() => step(it, 'lol')?.detail === 'lol 1.9.0 → 1.10.0');
});

test('gh is signed in with a code, and a code nobody types is a failed step', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  expect(step(it, 'github')).toMatchObject({
    state: 'skipped',
    detail: 'Not signed in to GitHub yet',
  });
  const [one, two] = await Promise.all([it.host.github(), it.host.github().catch(() => null)]);
  expect(one).toEqual({ url: 'https://github.com/login/device', code: 'AB12-CD34' });
  if (two !== null) expect(two).toEqual(one);
  expect(step(it, 'github')).toMatchObject({ state: 'doing', detail: 'AB12-CD34' });
  await sshd.write('gh-typed', 'no');
  await it.until(() => step(it, 'github')?.state === 'failed');

  await sshd.write('gh-typed', 'yes');
  await it.host.github();
  await it.until(() => step(it, 'github')?.detail === 'Signed in as octo');
  await it.until(() => it.host.box().facts?.gh === 'octo');
  expect(await sshd.read('gh-did')).toContain('setup-git');
});

test('events go on over a lost connection, and the box comes back by itself', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  it.host.watch(true);
  const { id } = await it.host.start({ dir: '~', kind: 'lol', line: '/goal x' });
  const got: LinkEvent[] = [];
  const follow = await it.host.follow(id, undefined, {
    events: (_from, _to, events) => void got.push(...events),
  });
  await it.until(() => it.session(id)?.state === 'working');
  sshd.cut();
  await it.until(() => it.host.box().state === 'offline');
  expect(it.host.sessions()).toHaveLength(1); // what was known stays to be seen
  await online(it);
  await it.host.say(id, 'finish');
  await it.until(() => it.session(id)?.state === 'done');
  expect(it.session(id)?.unseen).toBe(true);
  it.host.seen(id);
  expect(it.session(id)?.unseen).toBe(false);
  while (!got.some((event) => event.t === 'state' && event.state === 'done')) await Bun.sleep(5);
  const said = got.flatMap((event) => (event.t === 'say' ? [event.text] : []));
  expect(said).toEqual(['/goal x', 'finish']);
  follow.close();
  const page = await it.host.earlier(id, 100);
  expect(page.from).toBe(0);
});

test('a server that was installed anew: a yes to its key, then what waited waits again', async () => {
  await using old = await startSshd();
  await furnish(old);
  const kept = new Map<string, string>();
  const key = keyPair();
  const first = startHost(old, { kept, spec: { limit: 1 } });
  first.key = key;
  old.accept.add(key.publicKey);
  first.host.open();
  await online(first);
  const ran = await first.host.start({ dir: '~', kind: 'lol', line: '/goal one' });
  await first.until(() => first.session(ran.id)?.state === 'working');
  const waits = await first.host.start({ dir: '~', kind: 'lol', line: '/goal two' });
  expect(waits.state).toBe('queued');
  await first.host.close();

  await using fresh = await startSshd();
  await furnish(fresh);
  fresh.accept.add(key.publicKey);
  await fresh.shell(`mkdir -p '${old.home}'`);
  await using it = startHost(fresh, { kept, spec: { limit: 1 } });
  it.key = key;
  it.host.open();
  await it.until(() => it.host.box().state === 'refused');
  expect(it.host.box().why).toMatchObject({ code: 'host_key_changed', seen: fresh.fingerprint });
  it.host.open({ accept: fresh.fingerprint });
  await online(it);
  await it.until(() => it.session(waits.id)?.state === 'working');
  expect(it.session(waits.id)?.id).toBe(waits.id);
  expect(await fresh.read('lol-heard')).toBe('{"t":"line","text":"/goal two"}\n');
  // Set up from the beginning, as nothing of the old install is there.
  expect(await fresh.read('installs')).toBe('installed\n');
});

test('what ran on an install that is no more has ended, and can only be closed', async () => {
  await using old = await startSshd();
  await furnish(old);
  await using it = startHost(old);
  old.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'lol', line: '/goal one' });
  await it.until(() => it.session(id)?.state === 'working');
  // The same address, another install: no files, another key.
  await old.shell('tmux -L lol kill-server; rm -rf .lol/web');
  it.kept.set('hostkey', 'ssh-ed25519 AAAAtheoldone');
  it.host.open();
  await it.until(() => it.host.box().state === 'refused');
  it.host.open({ accept: old.fingerprint });
  await it.until(() => it.session(id)?.state === 'ended');
  expect(it.session(id)?.reason).toBe('The server was installed anew.');
  await expect(it.host.resume(id)).rejects.toThrow('installed anew');
  await it.host.end(id);
  expect(it.gone).toContain(id);
});

test('what stays on a server starts again when it was killed there', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'lol' });
  const got: LinkEvent[] = [];
  await it.host.follow(id, undefined, { events: (_from, _to, events) => void got.push(...events) });
  // The probe and the tail, as a server short of memory ends them; the connection stays.
  await sshd.shell(
    `pkill -9 -f '[t]ail -c .*${sshd.home}'; pkill -9 -P ${process.pid} -f 'eval "[$]s"'; true`,
  );
  it.vitals = 0;
  await it.until(() => it.vitals > 0);
  expect(it.host.box().state).toBe('online');
  await it.host.say(id, 'still there?');
  while (!got.some((event) => event.t === 'say')) await Bun.sleep(5);
  expect(got.filter((event) => event.t === 'hello')).toHaveLength(1);
});

test('all a page can ask of a server and its sessions gets there', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await sshd.shell('mkdir -p workspace/acme/shop/.git');
  await using it = startHost(sshd, { spec: { limit: 1 } });
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  expect((await it.host.dirs()).map(({ name }) => name)).toEqual(['acme/shop']);
  expect((await it.host.clone('acme/shop')).name).toBe('acme/shop'); // it is there already
  await expect(it.host.clone('no repo')).rejects.toThrow('no GitHub repo');
  await expect(it.host.clean(['nothing'])).rejects.toThrow('nothing of this kind');
  expect(await it.host.reclaim()).toEqual([]);

  const { id } = await it.host.start({ dir: '~/workspace/acme/shop', kind: 'lol', line: 'ask me' });
  await it.until(() => it.session(id)?.state === 'asking');
  await it.host.answer(id, [0]);
  await it.host.esc(id);
  await it.host.reset(id);
  await sshd.ends('lol-heard', '"/clear"}\n');
  expect((await it.host.resume(id)).state).toBe('asking'); // it runs: nothing to do
  const file = await it.host.upload(
    id,
    'a.txt',
    new Response('x').body as ReadableStream<Uint8Array>,
    1,
  );
  expect(file.path).toEndWith('/uploads/a.txt');

  let screen = '';
  const term = await it.host.terminal(id, 80, 24, {
    data: (bytes) => {
      screen += new TextDecoder().decode(bytes);
    },
    end: () => undefined,
  });
  while (!screen.includes('fake lol is up')) await Bun.sleep(5);
  term.close();

  // A higher limit lets the next one in.
  await it.host.say(id, '/goal x');
  await it.until(() => it.session(id)?.state === 'working');
  const next = await it.host.start({ dir: '~', kind: 'lol', line: '/goal y' });
  expect(next.state).toBe('queued');
  it.host.edit({ ...it.host.box(), limit: 2, name: 'renamed' });
  await it.until(() => it.session(next.id)?.state === 'working');
  expect(it.host.box().name).toBe('renamed');
});

test('a server that never stops talking is let go, and its flood is not kept', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd, { pauses: [9999] });
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  await sshd.write(
    'flood',
    // Few of them, again and again: it is the talking that is too much, not their number.
    Array.from({ length: 3000 }, (_, i) =>
      JSON.stringify({
        t: 'session',
        id: `s${i % 100}`,
        meta: { dir: '/x', kind: 'lol' },
        dir: '/x',
      }),
    ).join('\n'),
  );
  // The probe's own awk, from its next look on. No page is open.
  await sshd.write(
    'bin/awk',
    '#!/bin/sh\ncase "$*" in *page=*) while cat "$HOME/flood"; do :; done ;; *) exec /usr/bin/awk "$@" ;; esac\n',
    0o755,
  );
  sshd.cut();
  it.host.open();
  await it.until(() => it.host.box().why?.code === 'too_loud');
  expect(it.host.box().state).toBe('offline');
  expect(it.host.sessions().length).toBeLessThanOrEqual(100);
  const told = it.boxes.length;
  await sshd.shell('true');
  expect(it.boxes.length).toBe(told);
});

test('many pages that ask for the folders at once cost one look', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const before = sshd.commands.length;
  await Promise.all(Array.from({ length: 64 }, () => it.host.dirs()));
  expect(sshd.commands.length - before).toBeLessThanOrEqual(2);
});

test('a server with more sessions than there can be is let go', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd, { pauses: [9999] });
  sshd.accept.add(it.key.publicKey);
  await sshd.shell(
    `for i in $(seq 1 260); do mkdir -p .lol/web/s$i; echo '{"dir":"/x","kind":"lol"}' >.lol/web/s$i/meta.json; echo lol >.lol/web/s$i/kind; echo /x >.lol/web/s$i/dir; echo 0 >.lol/web/s$i/code; done`,
  );
  it.host.open();
  await it.until(() => it.host.box().why?.code === 'too_loud');
  expect(it.host.sessions().length).toBeLessThanOrEqual(250);
});

test('what a member may follow and read at once is counted, and given back', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'lol', line: '/goal x' });
  await it.until(() => it.session(id)?.state === 'working');
  const follow = () => it.host.follow(id, undefined, { events: () => undefined });
  const open = await Promise.all(Array.from({ length: 20 }, follow));
  await expect(follow()).rejects.toThrow('Too many sessions are open');
  open[0]?.close();
  open[0]?.close();
  const next = await follow();
  await expect(follow()).rejects.toThrow('Too many sessions are open');
  for (const each of [...open, next]) each.close();

  // Three reads at a time and sixty that wait; the one after those hears a no.
  const pages = Array.from({ length: 64 }, () => it.host.earlier(id, 100));
  const told = await Promise.allSettled(pages);
  expect(told.filter((each) => each.status === 'rejected')).toHaveLength(1);
});
