import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { LinkEvent } from '@web/protocol';
import { census } from '../testing/census';
import type { TermEnd } from './port';
import { furnish, online as isOnline, keyPair, startHost, type TestHost } from './testing/host';
import { closeLeft, type Sshd, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

/** With a page open: else the box is looked at every five seconds only. */
const online = (it: TestHost): Promise<void> => {
  it.host.watch(true);
  return isOnline(it);
};

test('events go on over a lost connection, and the box comes back by itself', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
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

test('a relay that starts anew calls a box online once it knows its sessions', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  const kept = new Map<string, string>();
  await using before = startHost(sshd, { kept });
  sshd.accept.add(before.key.publicKey);
  before.host.open();
  await online(before);
  await before.host.start({ dir: '~', kind: 'shell' });
  await before.host.close();
  await using it = startHost(sshd, { kept });
  sshd.accept.add(it.key.publicKey);
  const known: number[] = [];
  it.host.open();
  await it.until(() => {
    if (it.host.box().state === 'online') known.push(it.host.sessions().length);
    return known.length > 0;
  });
  expect(known).toEqual([1]);
});

test('a session that is looked at and left, again and again, leaves nothing here', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'lol' });
  for (let i = 0; i < 20; i += 1) {
    const follow = await it.host.follow(id, 0, { events: () => undefined });
    follow.close();
  }
  expect(census().Following ?? 0).toBeLessThan(5); // a last one may still lie on the stack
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

test('the look at a server starts again also beside a tmux of the user that stands still', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await sshd.shell('tmux new-session -d -s work');
  const tmux = Number(await sshd.shell(`tmux display-message -p '#{pid}'`));
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  process.kill(tmux, 'SIGSTOP');
  try {
    it.host.open();
    await online(it);
    await it.until(() => it.vitals > 0); // the question to tmux goes out right behind them
    await Bun.sleep(300);
    await sshd.shell(`pkill -9 -P ${process.pid} -f 'eval "[$]s"'; true`);
    it.vitals = 0;
    await it.until(() => it.vitals > 0);
  } finally {
    process.kill(tmux, 'SIGCONT');
  }
});

test('events go on when what sends them is killed again before it has said a word', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  // The first thing it asks for there kills it, for as long as `deadly` has lines.
  await sshd.shell(`cat >bin/stat <<'END' && chmod +x bin/stat
#!/bin/sh
if [ "$1" = -c ] && [ -s "$HOME/deadly" ]; then
  sed -i 1d "$HOME/deadly"
  kill -9 $PPID
fi
exec /usr/bin/stat "$@"
END`);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'lol' });
  const got: LinkEvent[] = [];
  await it.host.follow(id, undefined, { events: (_from, _to, events) => void got.push(...events) });
  await sshd.write('deadly', '1\n2\n');
  await sshd.shell(`pkill -9 -f '[t]ail -c .*${sshd.home}'; true`);
  while ((await sshd.read('deadly')) !== '') await Bun.sleep(5);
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

test('the folders of late are told with the server, also while it is away', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await sshd.shell('mkdir -p workspace/acme/shop workspace/acme/old');
  const kept = new Map<string, string>();
  const first = startHost(sshd, { kept });
  sshd.accept.add(first.key.publicKey);
  first.host.open();
  await online(first);
  expect(first.host.box().recent).toEqual([]);
  const start = (dir: string) => first.host.start({ dir, kind: 'shell' });
  for (const dir of ['~', '~/workspace/acme/old', '~/workspace/acme/shop', '~']) await start(dir);
  const names = (it: TestHost) => it.host.box().recent?.map(({ name }) => name);
  await first.until(() => names(first)?.[0] === '~');
  expect(names(first)).toEqual(['~', 'acme/shop', 'acme/old']);
  expect(first.boxes.at(-1)?.recent).toHaveLength(3); // the pages were told
  // One that is gone from the server is gone from here once somebody tries it.
  await sshd.shell('rm -r workspace/acme/old');
  await expect(start('~/workspace/acme/old')).rejects.toThrow('not on the server');
  await first.host.close();
  await sshd.listen(false);
  await using it = startHost(sshd, { kept });
  expect(names(it)).toEqual(['~', 'acme/shop']);
});

test('a terminal that ends takes its session off the list at once', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  // The probe's next look by itself is never here: what shows the end is the one asked for at once.
  const slow = 'read() { [[ $3 != 5 ]] || set -- "$1" "$2" 1000 "${@:4}"; builtin read "$@"; }';
  await Bun.write(`${sshd.home}/.bashrc`, slow);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await isOnline(it);
  const { id } = await it.host.start({ dir: '~', kind: 'shell' });
  let screen = '';
  const ended = Promise.withResolvers<TermEnd>();
  const term = await it.host.terminal(id, 80, 24, {
    data: (bytes) => {
      screen += new TextDecoder().decode(bytes);
    },
    end: ended.resolve,
  });
  while (!screen.includes('$')) await Bun.sleep(5);
  term.write(new TextEncoder().encode('\u0004'));
  expect(await ended.promise).toEqual({ code: 0 });
  await it.until(() => it.gone.includes(id));
});

const provider = (name: string) => ({ name, url: 'https://a.example.com', key: null, sort: null });

/**
 * A box that was set up, and offline until its server listens again. Its lol keeps in `read` with
 * what providers a session began.
 */
const away = async (sshd: Sshd, it: TestHost): Promise<void> => {
  await furnish(sshd);
  sshd.accept.add(it.key.publicKey);
  it.providers = [provider('before')];
  it.host.open();
  await online(it);
  await sshd.listen(false);
  await it.until(() => it.host.box().state === 'offline');
  await sshd.shell('mv .local/bin/lol real');
  await sshd.write(
    '.local/bin/lol',
    '#!/bin/sh\n[ -z "$LOL_LINK" ] || { cp ~/.lol/config.toml ~/part && mv ~/part ~/read; }\nexec bash ~/real "$@"\n',
    0o755,
  );
  // What the box is takes until `named` to say, and the steps of the setup come after that.
  await sshd.write('bin/hostname', '#!/bin/sh\nuntil [ -e ~/named ]; do sleep 0.02; done\n', 0o755);
};

const began = async (sshd: Sshd): Promise<string> => {
  for (;;) {
    const read = await sshd.read('read');
    if (read !== null) return read;
    await Bun.sleep(5);
  }
};

test('a session waits until the providers of now are written, and begins with them', async () => {
  await using sshd = await startSshd();
  await using it = startHost(sshd);
  await away(sshd, it);
  await sshd.listen(true);
  await online(it);
  // The next write of the config stands still until `go`.
  await sshd.write(
    'bin/sha256sum',
    '#!/bin/sh\nuntil [ -e ~/go ]; do sleep 0.02; done\nexec /usr/bin/sha256sum "$@"\n',
    0o755,
  );
  it.providers = [provider('now')];
  it.host.syncProviders();
  const started = it.host.start({ dir: '~', kind: 'lol' });
  // One that did not wait would be there by then; one that waits can never be.
  const first = await Promise.race([started.then(() => 'started'), Bun.sleep(1500)]);
  expect(first).toBeUndefined();
  await sshd.write('go', '');
  await started;
  expect(await began(sshd)).toContain('[now]');
  await sshd.write('named', '');
});

test('a session that starts during a new setup begins with the providers of now', async () => {
  await using sshd = await startSshd();
  await using it = startHost(sshd);
  await away(sshd, it);
  it.providers = [provider('now')];
  it.host.setup();
  await sshd.listen(true);
  await it.until(() => it.host.box().state === 'setup');
  await it.host.start({ dir: '~', kind: 'lol' });
  expect(await began(sshd)).toContain('[now]');
  expect(it.host.box().state).toBe('setup'); // its own step has not come to them yet
  await sshd.write('named', '');
});

test('after a restart of the server its shells are there before the page asks for them', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  const { id } = await it.host.start({ dir: '~', kind: 'shell' });
  await it.until(() => it.session(id)?.state === 'idle');
  await sshd.listen(false);
  sshd.cut();
  await it.until(() => it.host.box().state === 'offline');
  await sshd.shell('tmux -L lol kill-server; touch -d @1000000000 .lol/web/*/pid');
  const from = it.boxes.length;
  await sshd.listen(true);
  await it.until(() => it.boxes.slice(from).some(({ state }) => state === 'online'));
  expect(it.session(id)?.state).toBe('idle');
  expect(it.gone).toEqual([]);
  const ends: TermEnd[] = [];
  const terminal = await it.host.terminal(id, 80, 24, {
    data: () => undefined,
    end: (how) => void ends.push(how),
  });
  await Bun.sleep(300);
  expect(ends).toEqual([]);
  terminal.close();
});
