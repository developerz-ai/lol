import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { readFacts } from './facts';
import { runStep } from './setup';
import { furnish, online, startHost } from './testing/host';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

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
  // The next pause is hours long, and nothing of the flood that is still on its way counts.
  await sshd.shell('true');
  expect(it.host.box().state).toBe('offline');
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
  it.host.watch(true);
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

test('a processor is told as far as the server knows it', async () => {
  const cpuOf = async (...said: readonly string[]) => {
    const out = ['h', 'Ubuntu', 'x86_64', '2', '1', '1', '1', 'yes', 'yes', '1.0', 'me', ...said];
    const run = async () => ({ code: 0, out: `${out.join('\0')}\0`, err: '' });
    return (await readFacts({ run })).cpu;
  };
  const model = 'AMD Ryzen 7 5700U';
  // Of the machine, also where this user may use two threads of it.
  const whole = { model, cores: 8, threads: 16, mhz: 4374 };
  expect(await cpuOf(model, '8', '16', '4373.8579')).toEqual(whole);
  expect(await cpuOf(model, '0', '0', '')).toEqual({ model, cores: 2, threads: 2, mhz: null });
  expect(await cpuOf('', '8', '16', '1')).toBeUndefined();
});

test('of a machine that one may use only a part of, both numbers are the machine’s', async () => {
  await using sshd = await startSshd();
  await sshd.shell(`mkdir -p bin
    printf '#!/bin/sh\\necho 1\\n' >bin/nproc
    cat >bin/lscpu <<'END'
#!/bin/sh
case $1 in
  -p=*) printf '# Socket,Core\\n0,0\\n0,0\\n0,1\\n0,1\\n1,0\\n1,0\\n' ;;
  *) printf 'Model name:   Some CPU\\n  CPU max MHz:   3000.5\\n' ;;
esac
END
    chmod 755 bin/*`);
  const run = async (script: string) => {
    const out = await sshd.shell(`export PATH=$PWD/bin:$PATH\n${script}`);
    return { code: 0, out, err: '' };
  };
  const { cores, cpu } = await readFacts({ run });
  expect(cores).toBe(1);
  expect(cpu).toEqual({ model: 'Some CPU', cores: 3, threads: 6, mhz: 3001 });
});

test('a server that says too much about itself is cut short', async () => {
  const line = (out: string) => ({ run: async () => ({ code: 0, out, err: '' }) });
  const long = 'x'.repeat(100_000);
  const facts = await readFacts(line(`${`${long}\0`.repeat(11)}\0`));
  expect(JSON.stringify(facts).length).toBeLessThan(3000);
  const { detail } = await runStep(line(long), 'lol');
  expect(detail).toHaveLength(500);
});

test('a server that says nothing any more, though it is there, is offline and says why', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  await using it = startHost(sshd, { silentMs: 1000 });
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  // Nobody watches, so its next word is half a minute away.
  await it.until(() => it.boxes.some((box) => box.why?.code === 'silent'));
  expect(it.boxes.find((box) => box.why?.code === 'silent')?.state).toBe('offline');
  await it.until(() => it.host.box().why?.code !== 'silent'); // and it is tried again
});

test('a disk or a tmux that hangs does not hold up the rest of a look', async () => {
  await using sshd = await startSshd();
  await furnish(sshd);
  const pid = (await sshd.shell(`tmux new-session -d -s mine -P -F '#{pid}'`)).trim();
  expect(pid).toMatch(/^[1-9][0-9]+$/); // 0 would be this test itself
  await sshd.shell(`kill -STOP ${pid}`);
  await sshd.write(
    'bin/stat',
    '#!/bin/sh\ncase "$3" in @disk*) exec sleep 100 ;; esac\nexec /usr/bin/stat "$@"\n',
    0o755,
  );
  await using it = startHost(sshd);
  sshd.accept.add(it.key.publicKey);
  it.host.open();
  try {
    await it.until(() => it.vitals > 0);
    expect(it.host.box().vitals?.mem.total).toBeGreaterThan(0);
  } finally {
    await sshd.shell(`kill -CONT ${pid}`);
  }
});
