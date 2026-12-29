import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { Vitals } from '@web/protocol';
import { Keeper, oldBuildCache, RECLAIM_IDS } from './care';
import careScript from './scripts/care.sh' with { type: 'text' };
import common from './scripts/common.sh' with { type: 'text' };
import { makeNotes } from './testing/box';
import { testLine } from './testing/line';
import { closeLeft, type Sshd, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const GB = 1024 ** 3;
const at = (disk: number, mem = 10, load = 0): Omit<Vitals, 'at'> => ({
  cpu: 0,
  load: [load, load, load],
  mem: { used: mem, total: 100 },
  swap: { used: 0, total: 0 },
  disk: { used: disk, total: 100 },
  net: { rx: 0, tx: 0 },
  top: [],
});

/** A keeper whose box answers `out` to everything. */
const keeper = (out = '', notes = makeNotes(), auto?: boolean) => {
  const state = { now: 0, runs: [] as string[], changes: 0, cleaned: 0, out, code: 0 };
  const keep = new Keeper({
    line: {
      run: async (_script, options) => {
        state.runs.push((options?.args ?? []).join(' '));
        return { code: state.code, out: state.out, err: '' };
      },
    },
    notes,
    cores: () => 4,
    changed: () => {
      state.changes += 1;
    },
    cleaned: () => {
      state.cleaned += 1;
    },
    now: () => state.now,
    ...(auto === undefined ? {} : { auto }),
  });
  const settle = async (): Promise<void> => {
    for (let i = 0; i < 20; i += 1) await Promise.resolve();
  };
  return { keep, state, settle, notes };
};

/** A reading of a server that has been up for a month. */
const hear = ({ keep }: ReturnType<typeof keeper>, vitals: Omit<Vitals, 'at'>, up = 30 * 86_400) =>
  keep.hear(vitals, up);

const kinds = ({ keep }: ReturnType<typeof keeper>): string[] =>
  keep.care().alerts.map(({ kind, level, value }) => `${kind} ${level} ${value}`);

test('a value that swings around a line is one alert, and it ends only well below', () => {
  const it = keeper();
  hear(it, at(79));
  expect(kinds(it)).toEqual([]);
  it.state.now = 1000;
  hear(it, at(81));
  it.state.now = 2000;
  hear(it, at(78));
  expect(it.keep.care().alerts).toEqual([{ kind: 'disk', level: 'warn', value: 78, at: 1000 }]);
  it.state.now = 3000;
  hear(it, at(91));
  hear(it, at(88));
  expect(it.keep.care().alerts).toEqual([{ kind: 'disk', level: 'bad', value: 88, at: 3000 }]);
  hear(it, at(86));
  expect(kinds(it)).toEqual(['disk warn 86']);
  hear(it, at(76));
  expect(kinds(it)).toEqual([]);
});

test('memory counts when it stays, load per core, and a kill for six hours', () => {
  const it = keeper();
  hear(it, at(10, 97, 9));
  expect(kinds(it)).toEqual(['load warn 2.3']);
  it.state.now = 60_000;
  hear(it, at(10, 97, 16));
  expect(kinds(it)).toEqual(['memory bad 97', 'load bad 4']);
  it.keep.oom('node', false);
  hear(it, at(10, 20));
  expect(kinds(it)).toEqual(['oom bad node']);
  it.state.now += 6 * 60 * 60_000;
  hear(it, at(10, 20));
  expect(kinds(it)).toEqual([]);
  // The page hears of each change and of nothing else.
  const { changes } = it.state;
  hear(it, at(10, 20));
  expect(it.state.changes).toBe(changes);
});

test('a program at a ceiling of its own is no full server, and is told for half an hour', () => {
  const it = keeper();
  it.keep.oom('tsc', true);
  hear(it, at(10, 5));
  expect(kinds(it)).toEqual(['oom warn tsc']);
  // The server itself ran out: that is the worse news, and the next small one does not hide it.
  it.keep.oom('postgres', false);
  it.keep.oom('tsc', true);
  expect(kinds(it)).toEqual(['oom bad postgres']);
  it.keep.oom('node', false);
  expect(kinds(it)).toEqual(['oom bad node']);

  // Nobody can tell why: that is no word of a full server, and hides none.
  it.keep.oom('', null);
  expect(kinds(it)).toEqual(['oom bad node']);
  const unknown = keeper();
  unknown.keep.oom('', null);
  expect(kinds(unknown)).toEqual(['oom warn ']);

  const small = keeper();
  small.keep.oom('tsc', true);
  small.state.now = 30 * 60_000;
  hear(small, at(10, 5));
  expect(kinds(small)).toEqual([]);
});

test('what was killed before the server was started again is over', () => {
  const it = keeper();
  it.keep.oom('node', false);
  it.state.now = 60_000;
  hear(it, at(10, 5), 61);
  expect(kinds(it)).toEqual(['oom bad node']);
  hear(it, at(10, 5), 20);
  expect(kinds(it)).toEqual([]);
});

test('on a full disk nothing goes by itself, it is offered', async () => {
  const it = keeper(`packages ${2 * GB}\nbuilds ${3 * GB}\n`);
  for (let i = 0; i < 3; i += 1) {
    hear(it, at(99));
    await it.settle();
    it.state.now += 2 * 60 * 60_000;
  }
  expect(it.state.runs).toEqual(['measure']);
  expect(it.keep.care().lastClean).toBeUndefined();
  expect(it.keep.care().reclaim?.map(({ id }) => id)).toEqual(['builds', 'packages']);
  expect(kinds(it)).toEqual(['disk bad 99']);
  it.state.out = '5\n';
  expect(await it.keep.clean(['builds'])).toEqual({ freed: 5 });
});

test('where it may: over 80 % it says what could go, over 90 % that goes, once an hour', async () => {
  const out = `packages ${2 * GB}\njournal ${GB}\nsomething 5\nbuilds ${3 * GB}\n`;
  const it = keeper(out, makeNotes(), true);
  hear(it, at(85));
  await it.settle();
  hear(it, at(85));
  await it.settle();
  expect(it.state.runs).toEqual(['measure']);
  expect(it.keep.care().reclaim?.map(({ id }) => id)).toEqual(['builds', 'packages', 'journal']);

  it.state.out = '4000000000\n';
  it.state.now = 5000;
  for (let i = 0; i < 3; i += 1) {
    hear(it, at(95));
    await it.settle();
  }
  // Logs, crash dumps and old browsers are not made again by themselves: they are only offered.
  const auto = 'clean auto docker-build docker-images packages builds';
  expect(it.state.runs).toEqual(['measure', auto, 'measure']);
  expect(it.keep.care().lastClean).toEqual({ at: 5000, freed: 4_000_000_000, auto: true });
  expect(it.state.cleaned).toBe(1);
  it.state.now += 60 * 60_000;
  hear(it, at(95));
  await it.settle();
  expect(it.state.runs.filter((run) => run.startsWith('clean'))).toHaveLength(2);

  // A relay that starts anew still knows it.
  expect(keeper('', it.notes).keep.care().lastClean?.freed).toBe(4_000_000_000);
});

test('only what is on the list can be freed, and a failure is told', async () => {
  const it = keeper('', makeNotes(), true);
  await expect(it.keep.clean(['workspace', '../..'])).rejects.toThrow('nothing of this kind');
  expect(it.state.runs).toEqual([]);
  it.state.code = 1;
  await expect(it.keep.clean(['packages'])).rejects.toThrow('Nothing could be freed');
  await expect(it.keep.measure()).rejects.toThrow('could not be measured');
  // By itself: nobody is there to hear it.
  hear(it, at(99));
  await it.settle();
  expect(it.keep.care().lastClean).toBeUndefined();
});

test('of docker’s build cache counts what is old, unused and its own', () => {
  const now = Date.parse('2026-01-10T00:00:00Z');
  const entry = (more: object) => ({
    InUse: false,
    Shared: false,
    Size: 100,
    CreatedAt: '2025-12-01T00:00:00Z',
    LastUsedAt: '2026-01-01T00:00:00.5Z',
    ...more,
  });
  const answer = JSON.stringify({
    BuildCache: [
      entry({}),
      entry({ LastUsedAt: null }),
      entry({ InUse: true }),
      entry({ Shared: true }),
      entry({ LastUsedAt: '2026-01-09T00:00:00Z' }),
    ],
  });
  expect(oldBuildCache(answer, now)).toBe(200);
  expect(oldBuildCache('no docker', now)).toBe(0);
});

/** The functions of the script without a word to do: for one look at one of them. */
const functions = `set --\n${common}\n${careScript}`;

const BIG = 'head -c 2000000 /dev/zero';

/** A home with something in every cache, and next to each what has to stay. */
const fill = (sshd: Sshd) =>
  sshd.shell(`
    mkdir -p bin .npm/_cacache .bun/install/cache/{links/a,left@1} .cache/{yarn,pip,go-build/{0a,fuzz}}
    mkdir -p .cargo/registry/{cache,src} .cache/ms-playwright/{chromium-9,chromium-10,firefox-3} project
    for f in .npm/_cacache/a .bun/install/cache/links/a/f .bun/install/cache/left@1/f .cache/yarn/a \
      .cache/pip/a .cache/go-build/0a/x .cache/go-build/fuzz/x .cargo/registry/cache/a \
      .cargo/registry/src/a .cache/ms-playwright/{chromium-9,chromium-10,firefox-3}/chrome; do
      ${BIG} >"$f"
    done
    ln .bun/install/cache/left@1/f project/f
    # One install of Playwright is there and needs two of the three; another one is long gone.
    mkdir -p .cache/ms-playwright/.links project/playwright
    echo '{"browsers":[{"name":"chromium","revision":"10"},{"name":"firefox","revision":"3"}]}' \
      >project/playwright/browsers.json
    printf %s "$HOME/project/playwright" >.cache/ms-playwright/.links/a
    printf %s "$HOME/gone" >.cache/ms-playwright/.links/b
    # No installer of this machine has a part in it.
    for f in pnpm uv ccache curl; do cp bin/sudo bin/$f; done
    printf '#!/bin/sh\\necho "$FAKE_PS"\\n' >bin/ps
    chmod 755 bin/*`);

test('it frees caches and nothing beside them', async () => {
  await using sshd = await startSshd({ env: { FAKE_PS: 'node server.js' } });
  await fill(sshd);
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const keep = new Keeper({
    line: box.line,
    notes: makeNotes(),
    cores: () => 1,
    changed: () => undefined,
    cleaned: () => undefined,
  });
  const before = new Map((await keep.measure()).map(({ id, bytes }) => [id, bytes]));
  // npm, yarn, pip and cargo; what a project holds by a hard link is nothing to gain.
  expect(Math.round((before.get('packages') ?? 0) / 2_000_000)).toBe(4);
  expect(Math.round((before.get('builds') ?? 0) / 2_000_000)).toBe(1);
  expect(Math.round((before.get('browsers') ?? 0) / 2_000_000)).toBe(1);

  await keep.clean(RECLAIM_IDS);
  expect(keep.care().reclaim).toEqual([]);
  expect(
    (await sshd.shell('find .npm .bun .cache .cargo project/f -type f ! -path "*/.links/*" | sort'))
      .trim()
      .split('\n'),
  ).toEqual([
    '.bun/install/cache/links/a/f',
    '.cache/go-build/fuzz/x',
    '.cache/ms-playwright/chromium-10/chrome',
    '.cache/ms-playwright/firefox-3/chrome',
    '.cargo/registry/src/a',
    'project/f',
  ]);
});

test('a browser stays when nobody can tell who needs it', async () => {
  await using sshd = await startSshd({ env: { FAKE_PS: 'x' } });
  await fill(sshd);
  await sshd.write('project/playwright/browsers.json', 'not readable');
  expect(await sshd.shell(`${functions}\nold_browsers`)).toBe('');
  await sshd.shell('rm -r .cache/ms-playwright/.links');
  expect(await sshd.shell(`${functions}\nold_browsers`)).toBe('');
});

test('a tool that runs keeps its cache, in whatever way it was started', async () => {
  const now = [
    ['pip', '/usr/bin/python3 /usr/bin/pip3.11 install left'],
    ['pip', 'python3 -m pip install left'],
    ['bun', 'bunx cowsay'],
    ['bun', '/home/me/.bun/bin/bun add left'],
    ['yarn', 'node /opt/yarn-1.22.22/bin/yarn.js'],
    ['yarn', '/usr/bin/node /repo/.yarn/releases/yarn-4.1.0.cjs install'],
    ['npm', 'node /usr/lib/node_modules/npm/bin/npm-cli.js ci'],
    ['npm', 'npm install left'],
    ['pnpm', 'node /x/pnpm.cjs i'],
    ['cargo', '/home/me/.cargo/bin/cargo build'],
    ['apt', '/usr/bin/python3 /usr/bin/unattended-upgrade'],
    ['apt', '/usr/bin/dpkg --status-fd 43 --unpack --auto-deconfigure'],
    ['go', '/usr/local/go/pkg/tool/linux_amd64/compile -o x'],
  ];
  // Nobody installs: a person may say yes to it, but by itself it does not go.
  const about = [
    ['npm', 'npm run dev'],
    ['bun', 'bun server.ts'],
    ['go', '/home/me/go/bin/gopls'.replace('gopls', 'dlv')],
  ];
  await using sshd = await startSshd();
  const busy = async (mode: string, [tool, args]: readonly string[]) => {
    await sshd.write('bin/ps', `#!/bin/sh\necho '${args}'\n`, 0o755);
    return (await sshd.shell(`${functions}\nmode=${mode}; busy ${tool} && echo busy`)).trim();
  };
  for (const each of now) {
    expect([each[1], await busy('asked', each)]).toEqual([each[1], 'busy']);
    expect([each[1], await busy('auto', each)]).toEqual([each[1], 'busy']);
  }
  for (const each of about) {
    expect([each[1], await busy('asked', each)]).toEqual([each[1], '']);
    expect([each[1], await busy('auto', each)]).toEqual([each[1], 'busy']);
  }
  // A word that only holds the name is no such tool. This one runs on every Ubuntu, all day.
  const waits =
    '/usr/bin/python3 /usr/share/unattended-upgrades/unattended-upgrade-shutdown --wait';
  expect(await busy('auto', ['apt', waits])).toBe('');
  expect(await busy('auto', ['go', 'mongod --config /etc/mongo.conf'])).toBe('');
});

test('of images only what a build has left without a name goes', async () => {
  await using sshd = await startSshd();
  // id → tags and digests, and the comment of its last layer, as docker 29 gives them.
  await sshd.write(
    'bin/docker',
    `#!/bin/bash
case "$1 $2" in
'images -f') printf 'built\\ncommitted\\nimported\\n' ;;
'image inspect') shift 4; for id; do echo "$id 5000000"; done ;;
'history --format') case $4 in built) echo buildkit.dockerfile.v0 ;; committed) printf '\\nbuildkit.dockerfile.v0\\n' ;; *) echo 'Imported from -' ;; esac ;;
esac
`,
    0o755,
  );
  expect(await sshd.shell(`${functions}\nnameless`)).toBe('built 5000000\n');
});

test('apt keeps its packages while it installs them', async () => {
  await using sshd = await startSshd();
  await sshd.write('bin/sudo', '#!/bin/sh\n[ "$1" = -n ] && shift\nexec "$@"\n', 0o755);
  await sshd.write('bin/apt-get', '#!/bin/sh\necho "$@" >>~/apt-did\n', 0o755);
  const clean = (args: string) =>
    sshd.shell(`printf '#!/bin/sh\\necho "${args}"\\n' >bin/ps; chmod +x bin/ps
      ${functions}\nmay() { true; }; root() { "$@"; }; mode=auto; free packages; cat apt-did 2>/dev/null; true`);
  expect(await clean('/usr/bin/python3 /usr/bin/unattended-upgrade')).toBe('');
  expect(await clean('bash')).toBe('clean\n');
});

test('the cache of an installer that runs right now stays', async () => {
  await using sshd = await startSshd({
    env: { FAKE_PS: '/usr/bin/node /usr/bin/npm install left' },
  });
  await fill(sshd);
  using box = testLine(sshd);
  box.line.open();
  await box.next();
  const keep = new Keeper({
    line: box.line,
    notes: makeNotes(),
    cores: () => 1,
    changed: () => undefined,
    cleaned: () => undefined,
  });
  await keep.clean(['packages']);
  expect(await sshd.shell('ls -d .npm/_cacache .npm/_cacache/a .cache/*')).toBe(
    '.cache/go-build\n.cache/ms-playwright\n.npm/_cacache\n.npm/_cacache/a\n',
  );
});
