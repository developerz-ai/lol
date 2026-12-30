import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { readSeen, type Seen, startProbe } from './probe';
import common from './scripts/common.sh' with { type: 'text' };
import awk from './scripts/probe.awk' with { type: 'text' };
import script from './scripts/probe.sh' with { type: 'text' };
import { testLine } from './testing/line';
import { closeLeft, type Sshd, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

/** A /proc of two cores after `seconds`, with these processes: name, ticks of the CPU, pages. */
const machine = async (
  sshd: Sshd,
  seconds: number,
  busy: number,
  kills: number,
  procs: readonly (readonly [string, number, number])[],
): Promise<void> => {
  const files: Record<string, string> = {
    stat: `cpu  ${busy} 0 0 ${seconds * 200 - busy} 0 0 0 0 0 0\ncpu0 1 1 1 1\nintr 5 5\n`,
    meminfo:
      'MemTotal: 1000 kB\nMemFree: 1 kB\nMemAvailable: 400 kB\nSwapTotal: 50 kB\nSwapFree: 20 kB\n',
    loadavg: '1.50 0.75 0.10 2/300 4242\n',
    uptime: `${seconds}.00 9.00\n`,
    vmstat: `nr_free 1\noom_kill ${kills}\n`,
    'net/dev': `Inter-| Receive\n face |bytes\n    lo: 9 0 0 0 0 0 0 0 9 0\n  eth0: ${seconds * 100} 0 0 0 0 0 0 0 ${seconds * 10} 0\ndocker0:7 0 0 0 0 0 0 0 7 0\n`,
  };
  procs.forEach(([name, ticks, pages], i) => {
    files[`${i + 10}/stat`] =
      `${i + 10} (${name}) S 1 1 1 0 -1 4 0 0 0 0 ${ticks} 0 0 0 20 0 1 0 5 99999 ${pages} 1 1 1\n`;
  });
  for (const [path, text] of Object.entries(files)) await sshd.write(`proc/${path}`, text);
};

const start = async (options: Parameters<typeof startSshd>[0] = {}) => {
  const sshd = await startSshd(options);
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  return { sshd, box };
};

test.each([
  ['Out of memory', false],
  ['Memory cgroup out of memory', true],
  // Not for this user to read: neither which program it was, nor why.
  [null, null],
] as const)(
  'what the machine says, counted from one look to the next: %s',
  async (killed, capped) => {
    const { sshd, box } = await start();
    await sshd.write(
      'bin/dmesg',
      killed === null
        ? '#!/bin/sh\nexit 1\n'
        : `#!/bin/sh\necho "[1.2] ${killed}: Killed process 77 (bad) guy) total-vm:1kB"\n`,
      0o755,
    );
    for (const other of killed === null ? ['sudo', 'journalctl'] : []) {
      await sshd.write(`bin/${other}`, '#!/bin/sh\nexit 1\n', 0o755);
    }
    // The disk is the last thing of a look at the machine, asked with a `timeout`. The first look
    // stands there until all of the next numbers are written: the second one comes by itself.
    await sshd.write(
      'bin/timeout',
      `#!/bin/sh
echo >>~/looked
until [ -e ~/written ]; do sleep 0.01; done
exec /usr/bin/timeout "$@"
`,
      0o755,
    );
    await machine(sshd, 100, 100, 3, [
      ['idle one', 10, 2],
      ['kthread', 0, 0],
      ['we"ird) (x', 100, 1],
    ]);
    const seen: Seen[] = [];
    let look = (): void => undefined;
    const got = (t: Seen['t']) =>
      new Promise<Seen>((resolve) => {
        look = () => {
          const found = seen.find((each) => each.t === t);
          if (found !== undefined) resolve(found);
        };
        look();
      });
    let out = '';
    const pipe = await box.line.pipe(common + script, [awk, `${sshd.home}/proc`], {
      data: (bytes) => {
        out += bytes;
        const lines = out.split('\n');
        out = lines.pop() ?? '';
        seen.push(...lines.flatMap((line) => readSeen(line) ?? []));
        look();
      },
      end: () => undefined,
    });
    await sshd.ends('looked', '\n');
    // A second later: half of both cores were busy, most of that in the one with the odd name.
    await machine(sshd, 101, 200, 4, [
      ['idle one', 10, 2],
      ['kthread', 0, 0],
      ['we"ird) (x', 160, 1],
    ]);
    await sshd.write('written', '');
    pipe.send('all');
    const vitals = await got('vitals');
    expect(vitals).toMatchObject({
      up: 101,
      vitals: {
        cpu: 50,
        load: [1.5, 0.75, 0.1],
        mem: { used: 600 * 1024, total: 1000 * 1024 },
        swap: { used: 30 * 1024, total: 50 * 1024 },
        net: { rx: 100, tx: 10 },
        top: [
          { pid: 12, name: 'we"ird) (x', cpu: 30 },
          { pid: 10, name: 'idle one', cpu: 0 },
        ],
      },
    });
    const name = killed === null ? '' : 'bad) guy';
    expect(await got('oom')).toEqual({ t: 'oom', name, capped });
    pipe.close();
    box[Symbol.dispose]();
  },
);

test('it ends with its input, and leaves nothing behind', async () => {
  const { sshd, box } = await start();
  const seen: Seen[] = [];
  const probe = await startProbe(
    box.line,
    (what) => void seen.push(what),
    () => undefined,
    () => expect().fail('it says too much'),
  );
  while (!seen.some((each) => each.t === 'ready')) await Bun.sleep(5);
  // Only of this home: other tests of this process have scripts too.
  const running = () =>
    sshd.shell(
      `for p in $(pgrep -P ${process.pid} bash); do
        [ "$(readlink /proc/$p/cwd)" = "$HOME" ] && echo $p
      done | wc -l`,
    );
  expect(Number(await running())).toBeGreaterThan(1);
  probe.fast(true);
  probe.close();
  while (Number(await running()) > 1) await Bun.sleep(20);
  box[Symbol.dispose]();
});

test('a line that says nothing, or nonsense, is passed over', () => {
  for (const line of [
    '',
    'hello',
    '[1]',
    '{"t":"new thing"}',
    '{"t":"gone","id":"../x"}',
    '{"t":"session","id":"a.b","meta":{"dir":"/"}}',
    '{"t":"session","id":"ab","meta":null}',
  ]) {
    expect(readSeen(line)).toBeNull();
  }
  // Values of the wrong kind never reach the page as they are.
  expect(readSeen('{"t":"vitals","cpu":"x","load":7,"mem":[1],"top":[{"pid":1},null]}')).toEqual({
    t: 'vitals',
    up: 0,
    vitals: {
      cpu: 0,
      load: [0, 0, 0],
      mem: { used: 1, total: 0 },
      swap: { used: 0, total: 0 },
      disk: { used: 0, total: 0 },
      net: { rx: 0, tx: 0 },
      top: [],
    },
  });
  const odd = readSeen(
    '{"t":"session","id":"ab","live":true,"meta":{"dir":"/x","kind":"?"},"state":{"state":"asking","progress":7,"prs":[{"number":"1"},{"number":2,"url":"javascript:x"}],"ask":{"questions":[{"q":1},{"q":"Which?","options":["a",2]}],"until":5}}}',
  );
  expect(odd).toMatchObject({
    live: true,
    queued: false,
    meta: { kind: 'lol', dir: '/x', goal: null },
    state: {
      progress: [0, 0],
      prs: [{ number: 2, state: 'open' }],
      ask: { questions: [{ q: 'Which?', options: ['a'] }], until: 5 },
    },
  });
  expect(JSON.stringify(odd)).not.toContain('javascript');
});

test('a shell whose folder another user alone may see has none', () => {
  expect(readSeen('{"t":"front","id":"ab","dir":"","runs":"sudo"}')).toEqual({
    ...{ t: 'front', id: 'ab', dir: null, runs: 'sudo' },
  });
  expect(readSeen('{"t":"front","id":"a.b","dir":"/x","runs":null}')).toBeNull();
});

test('a text that is too long is cut, and one with no end is not kept', () => {
  const goal = 'g'.repeat(100_000);
  const line = { t: 'session', id: 'ab', dir: '/x', goal, meta: { dir: '/x', kind: 'lol' } };
  expect(JSON.stringify(readSeen(JSON.stringify(line)) ?? '').length).toBeLessThan(10_000);
  const others = Array.from({ length: 5000 }, (_, i) => ({ name: `n${i}`, path: '/', cmd: 'x' }));
  const seen = readSeen(JSON.stringify({ t: 'others', list: others }));
  expect(seen?.t === 'others' ? seen.list.length : null).toBe(100);
});
