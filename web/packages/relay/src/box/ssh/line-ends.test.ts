// A line that is told to stop: a key is deleted, or its member goes.
import { afterAll, expect, test } from 'bun:test';
import { frontOf } from '../testing/front';
import { testLine } from '../testing/line';
import { closeLeft, makeTestKey, startSshd } from '../testing/sshd';
import { makeGate } from './gate';

afterAll(closeLeft);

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

test('the last word gets through with every place taken, and what still ran is cut off', async () => {
  await using sshd = await startSshd();
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const sink = { data: () => undefined, end: () => undefined };
  for (let n = 0; n < 7; n += 1) await box.line.pipe('cat', [], sink);
  const hangs = 'until [ -e "$HOME/go" ]; do sleep 0.02; done; echo; echo late >"$HOME/$1"';
  const why = (run: Promise<unknown>) => run.catch((error: Error) => error.message);
  const ran = why(box.line.run(hangs, { args: ['ran'] }));
  const alone = why(box.line.runAnew(hangs, () => ['alone']));
  while (sshd.commands.length < 9) await Bun.sleep(1);
  const late = why(box.line.runAnew('true')); // it has yet to sign in
  expect((await box.line.last('echo "$1"', ['bye']))?.out).toBe('bye\n');
  for (const each of [ran, alone, late]) expect(await each).toContain('not connected');
  await sshd.write('go', '');
  await Bun.sleep(200);
  expect([await sshd.read('ran'), await sshd.read('alone')]).toEqual([null, null]);
  box.line.close();
  await expect(box.line.last('true', [])).rejects.toThrow('not connected');
});

test('the last word to one that is not connected ends what is on its way there, and the next try', async () => {
  await using sshd = await startSshd();
  await using front = await frontOf(sshd);
  using signing = testLine(front.sshd);
  front.hold(true);
  signing.line.open();
  while (sshd.connections() === 0) await Bun.sleep(1);
  await expect(signing.line.last('true', [])).rejects.toThrow('not connected');
  front.hold(false);
  while (sshd.connections() > 0 && signing.told.length === 0) await Bun.sleep(1);
  expect(signing.told).toEqual([]);

  await sshd.listen(false);
  sshd.logins.splice(0);
  using waiting = testLine(sshd, { pauses: [0.05] });
  waiting.line.open();
  await waiting.next();
  await expect(waiting.line.last('true', [])).rejects.toThrow('not connected');
  await sshd.listen(true);
  await Bun.sleep(200);
  expect([waiting.told.length, sshd.logins]).toEqual([1, []]);
});
