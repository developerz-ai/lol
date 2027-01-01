// Where a server stands, as it hears that itself: on a real one, whose `curl` is the test's.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { About } from './about';
import { makeNotes } from './testing/box';
import { furnish, online, startHost } from './testing/host';
import { closeLeft, type Sshd, type SshdOptions, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const DAY = 86_400_000;
const ASKED = '-fsS -m 5 https://www.cloudflare.com/cdn-cgi/trace\n';

const start = async (options: SshdOptions = {}) => {
  const sshd = await startSshd(options);
  await furnish(sshd);
  // So its installer, which has a `curl` of its own to call, is not needed.
  await sshd.shell('mkdir -p .local/bin && cp dist/lol .local/bin/');
  return sshd;
};
/** What is asked there, and what it answers from now on. */
const answers = (sshd: Sshd, program: 'curl' | 'wget', does: string): Promise<void> =>
  sshd.write(`bin/${program}`, `#!/bin/sh\necho "$*" >>~/asked\n${does}\n`, 0o755);

const join = async (sshd: Sshd, kept?: Map<string, string>, host = 'box-1.example.com') => {
  const it = startHost(sshd, { ...(kept !== undefined && { kept }), spec: { host } });
  sshd.accept.add(it.key.publicKey);
  return it;
};

test('a server says once where it stands, and again after a week or at another address', async () => {
  await using sshd = await start();
  await answers(sshd, 'curl', 'printf "fl=1f1\\nip=203.0.113.7\\nloc=DE\\ntls=off\\n"');
  const kept = new Map<string, string>();
  {
    await using it = await join(sshd, kept);
    it.host.open();
    await it.until(() => it.host.box().country === 'DE');
    expect(it.host.box().state).toBe('online');
  }
  // Nothing of what else it heard is kept.
  expect([...kept.values()].join()).not.toContain('203.0.113.7');

  // The relay starts again: it knows, and asks nothing.
  await answers(sshd, 'curl', 'echo loc=NL');
  {
    await using it = await join(sshd, kept);
    expect(it.host.box().country).toBe('DE');
    it.host.open();
    await online(it);
    await it.host.dirs();
    expect(await sshd.read('asked')).toBe(ASKED);
  }

  const note = JSON.parse(kept.get('country') ?? '{}');
  const aged = (): void => void kept.set('country', JSON.stringify({ ...note, at: 0 }));
  aged();
  {
    await using it = await join(sshd, kept);
    expect(it.host.box().country).toBe('DE');
    it.host.open();
    await it.until(() => it.host.box().country === 'NL');
  }
  // Not heard this time, it is where it was.
  aged();
  await answers(sshd, 'curl', 'exit 6');
  {
    await using it = await join(sshd, kept);
    it.host.open();
    await online(it);
    await sshd.ends('asked', ASKED.repeat(3));
    while (JSON.parse(kept.get('country') ?? '{}').at === 0) await Bun.sleep(5);
    expect(it.host.box().country).toBe('DE');
  }
  {
    await using it = await join(sshd, kept, 'box-2.example.com');
    expect(it.host.box().country).toBeUndefined();
    await answers(sshd, 'curl', 'echo loc=FR');
    it.host.open();
    await it.until(() => it.host.box().country === 'FR');
  }
});

test('one without curl asks by wget, and one with neither has no country', async () => {
  await using sshd = await start();
  // All programs of this machine but the two.
  await sshd.shell('ln -s /usr/bin/* bin/ 2>/dev/null; rm -f bin/curl bin/wget');
  sshd.env.PATH = `${sshd.home}/bin`;
  const kept = new Map<string, string>();
  await using it = await join(sshd, kept);
  it.host.open();
  await it.until(() => it.host.box().state === 'online');
  while (!kept.has('country')) await Bun.sleep(5);
  expect(it.host.box().country).toBeUndefined();

  kept.delete('country');
  await answers(sshd, 'wget', 'echo loc=JP');
  it.host.open();
  await it.until(() => it.host.box().country === 'JP');
});

test('a server that gets no answer is connected as fast as any, and nothing of it stays', async () => {
  await using sshd = await start();
  await answers(sshd, 'curl', 'trap "echo over >~/over; exit 1" TERM\nsleep 600 & wait');
  await using it = await join(sshd);
  it.host.open();
  await online(it);
  expect(await sshd.read('over')).toBeNull();
  await sshd.ends('asked', ASKED);
  // It is asked what it always is meanwhile.
  await it.host.dirs();
  expect(await sshd.read('over')).toBeNull();
  await sshd.ends('over', 'over\n');
  expect(it.host.box().country).toBeUndefined();
});

const about = (run: () => Promise<string>) => {
  const notes = makeNotes();
  const made = new About({
    line: { run: async () => ({ code: 0, out: await run(), err: '' }) },
    notes,
    host: () => 'box-1.example.com',
    changed: () => undefined,
  });
  return { made, notes };
};

test.each([
  ...['loc=XX', 'loc=T1', 'loc=de', 'loc=DEU', 'loc=', 'loc=D\u0415', 'x loc=DE', 'DE', ''],
  '<html>loc=DE</html>',
])('%p is no country', async (said) => {
  const { made, notes } = about(async () => `fl=1\n${said}\n`);
  await made.locate();
  expect(made.shown()).toEqual({});
  // That was an answer: it is not asked at every connection.
  expect(notes.get('country')).not.toBeNull();
});

test('a connection that is lost over it is no answer, and two at once ask once', async () => {
  const lost = about(() => Promise.reject(new RangeError('gone')));
  await lost.made.locate();
  expect(lost.notes.get('country')).toBeNull();
  let asked = 0;
  const { made, notes } = about(async () => {
    asked += 1;
    return 'loc=DE';
  });
  await Promise.all([made.locate(), made.locate()]);
  await made.locate();
  expect([asked, made.shown()]).toEqual([1, { country: 'DE' }]);
  expect(JSON.parse(notes.get('country') ?? '{}').at).toBeGreaterThan(Date.now() - DAY);
});
