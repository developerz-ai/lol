import { afterAll, expect, spyOn, test } from 'bun:test';
import { frontOf } from '../testing/front';
import { testLine } from '../testing/line';
import { closeLeft, makeTestKey, startSshd } from '../testing/sshd';
import { makeGate } from './gate';

afterAll(closeLeft);

test('a refused key is tried once and not again', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd, { key: makeTestKey() });
  box.line.open();
  expect(await box.next()).toBe('down refused_key refused');
  expect(box.problems[0]?.fix).toContain('ssh-ed25519 ');
  // The pauses are 0 here: a second try would be in before somebody else's whole sign-in.
  using other = testLine(sshd);
  other.line.open();
  expect(await other.next()).toBe('up key');
  expect(sshd.logins).toEqual(['publickey no', 'publickey ok']);
  await expect(box.line.run('true')).rejects.toThrow('not connected');
});

test('the key before it signs in first, and the new one where that is gone', async () => {
  await using sshd = await startSshd({ methods: ['publickey', 'password'], password: 'right' });
  const [before, key] = [makeTestKey(), makeTestKey()];
  using box = testLine(sshd, { before: before.privateKey, key });
  sshd.accept.add(before.publicKey);
  box.line.open();
  expect(await box.next()).toBe('up key');
  expect(sshd.logins).toEqual(['publickey ok']);
  // For one script, to see whether the new one works, there is no other.
  await expect(box.line.runAnew('true')).rejects.toThrow('does not accept your key');
  expect(sshd.logins.splice(0)).toEqual(['publickey ok', 'publickey no']);

  sshd.accept.clear();
  sshd.accept.add(key.publicKey);
  box.line.open();
  expect(await box.next()).toBe('up key');
  expect(sshd.logins.splice(0)).toEqual(['publickey no', 'publickey ok']);

  // Nobody tries it beside a password: each one that is refused counts there.
  sshd.accept.clear();
  box.line.open({ password: 'wrong' });
  expect(await box.next()).toBe('down bad_box_password refused');
  expect(sshd.logins).toEqual(['password no']);
});

test('a sign-in that waits its turn does not use a key that is deleted meanwhile', async () => {
  await using sshd = await startSshd();
  const [before, key] = [makeTestKey(), makeTestKey()];
  sshd.accept.add(before.publicKey);
  const gate = makeGate();
  const { promise: held, resolve: go } = Promise.withResolvers<void>();
  const first = gate.pass(`127.0.0.1 ${sshd.port}`, () => held);
  const options: { before?: string } = { before: before.privateKey };
  const both = Object.assign(options, { key, gate });
  using box = testLine(sshd, both);
  using closed = testLine(sshd, both);
  box.line.open();
  closed.line.open();
  await Bun.sleep(5);
  delete options.before;
  closed.line.close();
  go();
  await first;
  expect(await box.next()).toBe('down refused_key refused');
  await Bun.sleep(50);
  // One of them asked, with the key that is left: whoever was let go of signs in nowhere.
  expect(sshd.logins).toEqual(['publickey no']);
});

test('a sign-in under way ends when its key is deleted, and one with a password goes on', async () => {
  await using sshd = await startSshd({ methods: ['publickey', 'password'], password: 'right' });
  await using front = await frontOf(sshd);
  const [before, key] = [makeTestKey(), makeTestKey()];
  sshd.accept.add(before.publicKey);
  const options: { before?: string } = { before: before.privateKey };
  using box = testLine(front.sshd, Object.assign(options, { key }));
  const begin = async (given?: { readonly password: string }): Promise<void> => {
    front.hold(true);
    box.line.open(given);
    while (sshd.connections() === 0) await Bun.sleep(1);
  };
  await begin();
  delete options.before;
  box.line.forgetBefore();
  front.hold(false);
  expect(await box.next()).toBe('down offline');
  expect(await box.next()).toBe('down refused_key refused');
  expect(sshd.logins.splice(0)).toEqual(['publickey no']);

  await front.released();
  options.before = before.privateKey;
  await begin({ password: 'right' });
  box.line.forgetBefore();
  front.hold(false);
  expect(await box.next()).toBe('up password');
});

test('a wrong password costs one failure, not one per method', async () => {
  await using sshd = await startSshd({ methods: ['publickey', 'password'], password: 'right' });
  using box = testLine(sshd, { key: makeTestKey() });
  box.line.open({ password: 'wrong' });
  expect(await box.next()).toBe('down bad_box_password refused');
  expect(sshd.logins).toEqual(['password no']);
});

test('a server without passwords gets the key instead, and says so when it refuses that', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd, { key: makeTestKey() });
  box.line.open({ password: 'any' });
  expect(await box.next()).toBe('down no_password_login refused');

  using known = testLine(sshd);
  known.line.open({ password: 'any' });
  expect(await known.next()).toBe('up key');
});

test('the password signs in, also where the server asks for it by keyboard', async () => {
  for (const method of ['password', 'keyboard-interactive'] as const) {
    await using sshd = await startSshd({ methods: [method], password: 'right' });
    using box = testLine(sshd, { key: makeTestKey() });
    box.line.open({ password: 'right' });
    expect(await box.next()).toBe('up password');
  }
});

test('another host key is refused before anything is signed', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.pinned = 'ssh-ed25519 AAAAsomebodyelse';
  box.line.open();
  expect(await box.next()).toBe('down host_key_changed refused');
  expect(sshd.logins).toEqual([]);
  expect(box.pinned).toBe('ssh-ed25519 AAAAsomebodyelse');
});

const otherKey = 'ssh-ed25519 AAAAsomebodyelse';

test('a password never leaves for a server whose key changed', async () => {
  await using sshd = await startSshd({ methods: ['password'], password: 'right' });
  using box = testLine(sshd);
  box.pinned = otherKey;
  box.line.open({ password: 'right' });
  expect(await box.next()).toBe('down host_key_changed refused');
  // The one it shows is told, to be asked about.
  expect(box.problems[0]?.seen).toBe(sshd.fingerprint);
  box.line.open({ password: 'right', accept: 'SHA256:another' });
  expect(await box.next()).toBe('down host_key_changed refused');
  expect(sshd.logins).toEqual([]);
  expect(box.pinned).toBe(otherKey);
});

test('a key that changed again between the question and the answer is refused', async () => {
  await using first = await startSshd();
  await using second = await startSshd();
  using box = testLine(first);
  box.pinned = otherKey;
  box.line.open();
  await box.next();
  const asked = box.problems[0]?.seen ?? '';
  using now = testLine(second);
  now.pinned = otherKey;
  now.line.open({ accept: asked });
  expect(await now.next()).toBe('down host_key_changed refused');
  expect(now.problems[0]?.seen).toBe(second.fingerprint);
  expect(now.pinned).toBe(otherKey);
});

test('the accepted key takes the place of the old one, also when the sign-in then fails', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd, { key: makeTestKey() });
  box.pinned = otherKey;
  box.line.open({ accept: sshd.fingerprint });
  expect(await box.next()).toBe('down refused_key refused');
  expect(box.pinned).toBe(sshd.hostKey);

  using known = testLine(sshd);
  known.pinned = otherKey;
  known.line.open({ accept: sshd.fingerprint });
  expect(await known.next()).toBe('up key');
  expect(known.pinned).toBe(sshd.hostKey);
});

test('the host key is kept at the first use', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  expect(await box.next()).toBe('up key');
  expect(box.pinned).toBe(sshd.hostKey);
});

test('no server there: it says so and tries again until there is one', async () => {
  await using sshd = await startSshd();
  await sshd.listen(false);
  using box = testLine(sshd);
  box.line.open();
  expect(await box.next()).toBe('down no_ssh');
  await sshd.listen(true);
  while ((await box.next()) !== 'up key') expect(box.told.at(-1)).toBe('down no_ssh');
});

test('a lost connection ends what ran on it and comes back', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const running = box.line.run('sleep 20').catch((error: Error) => error.message);
  const ended = Promise.withResolvers<string>();
  let heard = '';
  await box.line.pipe('echo hello; cat', [], {
    data: (bytes) => {
      heard += bytes;
      if (heard === 'hello\n') sshd.cut();
    },
    end: () => ended.resolve('ended'),
  });
  expect(await running).toContain('not connected');
  expect(await ended.promise).toBe('ended');
  expect(await box.next()).toBe('down offline');
  expect(await box.next()).toBe('up key');
  expect((await box.line.run('echo back')).out).toBe('back\n');
});

test('a script gives its output, its errors and its exit code', async () => {
  await using sshd = await startSshd();
  await sshd.write('.bashrc', 'echo noise from a start-up file\n');
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const ran = await box.line.run('cat; echo "$1" >&2; exit 7', { args: ["it's"], input: 'in' });
  expect(ran).toEqual({ code: 7, out: 'in', err: "it's" });
});

test('of what a script complains the end is kept', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const { err } = await box.line.run('head -c 200000 /dev/zero | tr "\\0" x >&2; echo why >&2');
  expect(err.length).toBe(4000);
  expect(err).toEndWith('why');
});

test('a script that does not end in time is let go', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  await expect(box.line.run('sleep 20', { timeoutMs: 20 })).rejects.toThrow('too long');
});

test('more channels than one connection allows go over a second one', async () => {
  await using sshd = await startSshd({ maxSessions: 2 });
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const heard: string[] = [];
  const all = Promise.withResolvers<void>();
  const pipes = [];
  for (let i = 0; i < 5; i += 1) {
    pipes.push(
      await box.line.pipe('echo here; cat', [], {
        data: (bytes) => {
          if (heard.push(`${i} ${bytes}`) === 5) all.resolve();
        },
        end: () => undefined,
      }),
    );
  }
  expect((await box.line.run('echo ran')).out).toBe('ran\n');
  expect(sshd.connections()).toBe(3);
  await all.promise;
  expect(heard.toSorted()).toEqual([0, 1, 2, 3, 4].map((i) => `${i} here\n`));
  for (const pipe of pipes) pipe.close();
});

test('while somebody is there a channel is open ahead, and it takes nobody else a place', async () => {
  await using sshd = await startSshd({ maxSessions: 1 });
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  box.line.expect(true);
  while (sshd.commands.length < 1) await Bun.sleep(5);
  // The one channel this server gives is that one: a script that needs another cannot run here.
  for (const n of ['1', '2', '3']) expect((await box.line.run(`echo ${n}`)).out).toBe(`${n}\n`);
  expect(sshd.connections()).toBe(1);
  box.line.expect(false);
  const channel = await box.line.terminal('echo mine', [], { cols: 80, rows: 24 });
  channel.close();
  expect(sshd.connections()).toBeLessThanOrEqual(2);
});

test("a connection made for one script is nobody else's", async () => {
  await using sshd = await startSshd({ maxSessions: 2 });
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const alone = box.line.runAnew('until [ -e "$HOME/go" ]; do sleep 0.02; done');
  while (sshd.connections() < 2 || sshd.commands.length < 1) await Bun.sleep(5);
  let ended = false;
  const pipes = await Promise.all(
    [1, 2, 3].map(() =>
      box.line.pipe('cat', [], {
        data: () => undefined,
        end: () => {
          ended = true;
        },
      }),
    ),
  );
  await sshd.write('go', '');
  await alone;
  while (sshd.connections() > 2) await Bun.sleep(5); // its own is gone
  await box.line.run('true');
  expect(ended).toBe(false);
  for (const pipe of pipes) pipe.close();
});

test('a line that is closed ends the script that has a connection to itself as well', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const alone = box.line.runAnew('until [ -e "$HOME/go" ]; do sleep 0.02; done');
  const ended = alone.catch((error: Error) => error.message);
  while (sshd.connections() < 2 || sshd.commands.length < 1) await Bun.sleep(5);
  box.line.close();
  expect(await ended).toContain('not connected');
  while (sshd.connections() > 0) await Bun.sleep(5);
});

test('who has little time does not wait for one more connection to be made', async () => {
  await using sshd = await startSshd();
  await using front = await frontOf(sshd);
  using box = testLine(front.sshd);
  box.line.open();
  await box.next();
  const sink = { data: () => undefined, end: () => undefined };
  for (let n = 0; n < 8; n += 1) await box.line.pipe('cat', [], sink); // all its places
  front.stand();
  const run = box.line.run('true', { timeoutMs: 50 }).catch((error: Error) => error.message);
  expect(await Promise.race([run, Bun.sleep(5000)])).toContain('too long');
});

test('a big stream goes in whole', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const chunk = new Uint8Array(1024 * 1024).fill(65);
  const input = new ReadableStream<Uint8Array>({
    start: (to) => {
      for (let i = 0; i < 6; i += 1) to.enqueue(chunk);
      to.close();
    },
  });
  expect((await box.line.run('wc -c', { input })).out.trim()).toBe(String(6 * chunk.length));
});

test('a script that answers without an end is stopped', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  await expect(box.line.run('yes')).rejects.toThrow('too much');
  await expect(box.line.run('yes >&2')).rejects.toThrow('too much');
  await expect(box.line.run('echo 12345', { max: 5 })).rejects.toThrow('too much');
  expect((await box.line.run('echo 1234', { max: 5 })).out).toBe('1234\n');
});

test('what a server does not take in is kept up to a megabyte, and then refused', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  // It reads one line, and then nothing more until there is a file.
  const pipe = await box.line.pipe(
    'read -r _; until [ -e "$HOME/go" ]; do sleep 0.02; done; wc -c >"$HOME/got"',
    [],
    {
      data: () => undefined,
      end: () => undefined,
      quiet: true,
    },
  );
  pipe.write('\n');
  const part = 'x'.repeat(64 * 1024);
  let taken = 0;
  while (pipe.write(part)) {
    taken += part.length;
    if (taken > 64 * 1024 * 1024) break;
    await new Promise((resolve) => setImmediate(resolve));
  }
  expect(taken).toBeLessThan(8 * 1024 * 1024);
  // Small things are refused then as well: they would come out of order.
  expect(pipe.write('y'.repeat(part.length))).toBe(false);
  await sshd.write('go', '');
  pipe.close();
});

test('a server that never hangs up keeps no socket open here', async () => {
  await using sshd = await startSshd();
  await using front = await frontOf(sshd);
  using box = testLine(front.sshd);
  box.line.open();
  await box.next();
  box.line.close();
  await front.released();
});

test('a server that stands still ends what is asked of it in time', async () => {
  await using sshd = await startSshd();
  await using front = await frontOf(sshd);
  using box = testLine(front.sshd);
  box.line.open();
  await box.next();
  front.stand();
  await expect(box.line.run('true', { timeoutMs: 50 })).rejects.toThrow('too long');
});

test('one that was steady for a while and is let go has no old pauses to pay for', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd, { pauses: [9999, 9999, 9999, 9999, 0, 9999] });
  const why = { code: 'too_loud', message: 'It sends too much.' };
  using clock = spyOn(performance, 'now');
  let now = 0;
  clock.mockImplementation(() => now);
  box.line.open();
  await box.next();
  for (let month = 0; month < 3; month += 1) {
    now += 30 * 24 * 60 * 60_000;
    box.line.letGo(why);
    expect(await box.next()).toBe('down too_loud');
    expect(await box.next()).toBe('up key');
  }
});

test('one that is let go comes back later, after longer and longer pauses', async () => {
  await using sshd = await startSshd();
  // The first four pauses are for a connection that was lost; this one begins after them.
  using box = testLine(sshd, { pauses: [9999, 9999, 9999, 9999, 0, 9999] });
  box.line.open();
  await box.next();
  const why = { code: 'too_loud', message: 'It sends too much.' };
  box.line.letGo(why);
  expect(box.line.up).toBe(false);
  expect(await box.next()).toBe('down too_loud');
  expect(await box.next()).toBe('up key');
  box.line.letGo(why);
  expect(await box.next()).toBe('down too_loud');
  await sshd.shell('true');
  expect(box.told).toHaveLength(4);
  // Somebody presses "connect": then at once.
  box.line.open();
  expect(await box.next()).toBe('up key');
});

test('a server that starts up and cuts the sign-in is not asked again at once', async () => {
  await using sshd = await startSshd();
  await using front = await frontOf(sshd);
  front.cut();
  // Three failures lock the relay out for ten minutes: the quick pauses are not for this.
  using box = testLine(front.sshd, { pauses: [0, 0, 0, 0, 9999] });
  box.line.open();
  expect(await box.next()).toBe('down cut');
  await Bun.sleep(50);
  expect(box.told).toHaveLength(1);
});

test('one that is away is tried at once when somebody comes to look', async () => {
  await using sshd = await startSshd();
  await sshd.listen(false);
  using box = testLine(sshd, { pauses: [9999] });
  box.line.open();
  expect(await box.next()).toBe('down no_ssh');
  await sshd.listen(true);
  box.line.expect(true);
  expect(await box.next()).toBe('up key');
});
