import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { advanceClock } from '@ultimat3/testing';
import { furnish, online, startHost, step, type TestHost } from './testing/host';
import { closeLeft, type SshdOptions, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

/** No page ever sees one state with the step or the reason of another. */
const sameTogether = (it: TestHost): void => {
  for (const box of it.boxes) {
    const failed = box.setup[0]?.state === 'failed';
    expect([failed, box.why !== undefined]).toEqual(Array(2).fill(box.state === 'refused'));
  }
};

test('a refused key stops there, and a password then brings the key', async () => {
  const methods = ['publickey', 'password'] as const;
  await using sshd = await startSshd({ methods, password: 'right', readsKeys: true });
  await furnish(sshd);
  await using it = startHost(sshd);
  it.host.open();
  await it.until(() => it.host.box().state === 'refused');
  expect(it.host.box().why?.code).toBe('refused_key');
  expect(step(it, 'connect')?.state).toBe('failed');
  await expect(it.host.dirs()).rejects.toThrow('not connected');

  it.host.open({ password: 'wrong' });
  await it.until(() => it.host.box().why?.code === 'bad_box_password');

  // Two failures: a third one, and nobody could try again for ten minutes.
  it.host.open({ password: 'right' });
  await online(it);
  expect(await sshd.read('.ssh/authorized_keys')).toBe(`${it.key.publicKey}\n`);
  expect(sshd.logins.slice(-2)).toEqual(['password ok', 'publickey ok']);
  expect(it.host.box().why).toBeUndefined();
  sameTogether(it);
  expect([...it.kept.values()].join()).not.toContain('right');
});

/** One that nobody has said yes to, and what it would be given. */
const meets = async (options: SshdOptions = {}) => {
  await using made = new AsyncDisposableStack();
  const sshd = made.use(
    await startSshd({
      ...{ methods: ['publickey', 'password'], password: 'pa55', readsKeys: true },
      ...options,
    }),
  );
  await furnish(sshd);
  const it = made.use(startHost(sshd, { isNew: true }));
  it.providers = [{ name: 'a', url: 'https://a.example.com', key: 'k-1', sort: null }];
  it.token = 'token-of-another-box';
  const all = made.move();
  return { sshd, it, [Symbol.asyncDispose]: () => all.disposeAsync() };
};
const asked = (it: TestHost): Promise<void> => it.until(() => it.host.box().why?.isFirst === true);

test('a new server gets nothing before the yes to its key, and the password with it', async () => {
  await using at = await meets();
  const { it, sshd } = at;
  it.host.open({ password: 'pa55' });
  await asked(it);
  expect(it.host.box()).toMatchObject({
    state: 'refused',
    why: { keyType: 'ED25519', seen: sshd.fingerprint },
  });
  // It waits for a person, and nothing went wrong.
  expect(step(it, 'connect')).toEqual({ id: 'connect', state: 'todo' });
  await Bun.sleep(100);
  expect([sshd.logins, sshd.commands]).toEqual([[], []]);
  expect(JSON.stringify([...it.kept, ...it.boxes])).not.toContain('pa55');

  it.host.open({ accept: sshd.fingerprint });
  await online(it);
  expect(sshd.logins).toEqual(['password ok', 'publickey ok']);
  expect(await sshd.read('gh-token')).toBe('token-of-another-box\n');
  // From here on it is known, and nobody is asked.
  sshd.cut();
  await it.until(() => it.host.box().state === 'offline');
  await online(it);
  expect(it.boxes.filter(({ why }) => why?.isFirst).length).toBe(1);
});

test('the password does not wait for a yes to a key that nobody was shown', async () => {
  await using at = await meets();
  const { it, sshd } = at;
  it.host.open({ password: 'pa55' });
  await asked(it);
  it.host.open({ accept: 'SHA256:shown' });
  await it.until(() => step(it, 'connect')?.state === 'failed');
  expect(it.host.box().why).toMatchObject({ code: 'host_key_changed', seen: sshd.fingerprint });
  it.host.open({ accept: sshd.fingerprint });
  await it.until(() => it.host.box().why?.code === 'refused_key');
  expect(sshd.logins).toEqual(['publickey no']);
});

test('one that was off when it was added waits for a yes when it is back, with nobody there', async () => {
  await using at = await meets();
  const { it, sshd } = at;
  sshd.accept.add(it.key.publicKey);
  await sshd.listen(false);
  it.host.open();
  await it.until(() => it.host.box().state === 'offline');
  await sshd.listen(true);
  await asked(it);
  // As the relay does it when it starts again.
  await it.host.close();
  await using next = startHost(sshd, { kept: it.kept, isNew: true });
  next.host.open();
  await asked(next);
  expect([sshd.logins, sshd.commands]).toEqual([[], []]);
});

test('a server that does not go by the file the key was put in says so', async () => {
  await using sshd = await startSshd({ methods: ['publickey', 'password'], password: 'right' });
  await furnish(sshd);
  await using it = startHost(sshd);
  it.host.open({ password: 'right' });
  await it.until(() => it.host.box().state === 'refused');
  expect(it.host.box().why?.message).toContain('still refuses it');
  sameTogether(it);
  // Somebody puts that right there and presses "connect".
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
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
  // Read off this very machine.
  const { cpu, cores } = it.host.box().facts ?? expect.unreachable('no facts');
  expect(cpu?.model).toMatch(/./);
  expect(cpu?.cores).toBeGreaterThan(0);
  expect(cpu?.threads).toBeGreaterThanOrEqual(Math.max(cores, cpu?.cores ?? 0));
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

test('lol there is brought up to date once a day, and one built by hand is left alone', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  await sshd.write('lol-new', '10.0.0');
  const comesBack = async (days: number): Promise<string | undefined> => {
    const note = JSON.parse(it.kept.get('setup') ?? '{}');
    // `github` is looked at after lol, each time: once it is told anew, lol's turn is over.
    const steps = note.steps.map((each: { id: string }) =>
      each.id === 'github' ? { id: 'github', state: 'skipped', detail: 'before' } : each,
    );
    it.kept.set('setup', JSON.stringify({ steps, lolAt: note.lolAt - days * 24 * 3_600_000 }));
    await using next = startHost(sshd, { kept: it.kept });
    next.key = it.key;
    next.host.open();
    await next.until(() => step(next, 'github')?.detail !== 'before');
    return step(next, 'lol')?.detail;
  };
  await it.host.close();
  expect(await comesBack(0.9)).toBe('lol 9.9.9');
  expect(await comesBack(0.2)).toBe('lol 9.9.9 → 10.0.0');
  await sshd.write('lol-version', '10.0.0-dev');
  await sshd.write('lol-new', '11.0.0');
  expect(await comesBack(1)).toBe('lol 10.0.0-dev');
});

test('a server that stays connected gets the new lol as well', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd, { lolEachMs: 1500 });
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await it.until(() => step(it, 'lol')?.detail === 'lol 9.9.9');
  await sshd.write('lol-new', '10.0.0');
  advanceClock(1500);
  await it.until(() => step(it, 'lol')?.detail === 'lol 9.9.9 → 10.0.0');
  expect(it.boxes.filter(({ state }) => state === 'offline')).toEqual([]);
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

test('a gh that talks and talks is no gh', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  await online(it);
  await sshd.write('bin/gh', '#!/bin/sh\nexec yes "wait a moment"\n', 0o755);
  await expect(it.host.github()).rejects.toThrow('gave no code');
});
