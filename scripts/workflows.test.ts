// The workflows' own logic, against fakes: ci/*.sh with fake `gh`, `sudo`, `apt-get` and `sleep`
// on PATH, the cache-prune jq filter over a fixture list, and the shape of ci.yml and release.yml
// where a wrong line would let a run pass without grading (ci-parity.test.ts holds the legs).

import { afterAll, describe, expect, test } from 'bun:test';
import { generateKeyPairSync } from 'node:crypto';
import {
  appendFileSync,
  chmodSync,
  copyFileSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';
import { TIDY_MAJOR } from './lib/llvm';
import { jobBody, jobIds, parseLegs, parseMacosLegs } from './lib/workflow';

const root = join(import.meta.dir, '..');
const read = (path: string): string => readFileSync(join(root, path), 'utf8');
const ci = read('.github/workflows/ci.yml');
const release = read('.github/workflows/release.yml');
const prune = read('.github/workflows/cache-prune.yml');
const images = read('.github/workflows/web-images.yml');
const scratch = mkdtempSync(join(tmpdir(), 'lol-workflows-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

/** GitHub expressions, built so this file holds no literal one. */
const expr = (inner: string): string => ['${{ ', inner, ' }}'].join('');

/** A directory of fake programs that log their argv to `calls`, one line each. */
function fakes(programs: Readonly<Record<string, string>>): { dir: string; calls: () => string[] } {
  const dir = mkdtempSync(join(scratch, 'fakes-'));
  const log = join(dir, 'calls');
  writeFileSync(log, '');
  for (const [name, body] of Object.entries(programs)) {
    writeFileSync(join(dir, name), `#!/bin/sh\necho "${name} $*" >> '${log}'\n${body}\n`);
    chmodSync(join(dir, name), 0o755);
  }
  const calls = (): string[] => readFileSync(log, 'utf8').trim().split('\n').filter(Boolean);
  return { dir, calls };
}

/** The `- name: <name>` step of a job, up to the next step. */
const step = (body: string, name: string): string =>
  body.split(`- name: ${name}\n`)[1]?.split(/\n\s+- (?:name|uses|run|if|id):/)[0] ?? '';

describe('ci/apt-tools.sh (CI11)', () => {
  const script = join(root, 'ci', 'apt-tools.sh');

  const strict = '-o APT::Update::Error-Mode=any update';
  const get =
    'apt-get -qq -o Dpkg::Options::=--force-unsafe-io -o Acquire::Retries=2 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20';
  const install = `${get} install -y --no-install-recommends --fix-broken`;

  /** `cached`: packages GitHub's cache restored; `broken`: they do not install. The offline install
   * also fails, as apt's does, when a package asked for by name is not among them. */
  async function apt(
    o: { updateFailures?: number; cached?: readonly string[]; broken?: boolean } = {},
    packages = ['ninja-build', 'clang-19'],
  ) {
    const dir = mkdtempSync(join(scratch, 'apt-'));
    const [sources, archives, debs] = ['sources', 'archives', 'debs'].map((d) => join(dir, d));
    for (const d of [sources, archives]) mkdirSync(d as string);
    writeFileSync(`${sources}/microsoft-prod.list`, 'deb https://packages.microsoft.com/x y\n');
    writeFileSync(`${sources}/other.sources`, 'URIs: https://hangs.example/repos\n');
    writeFileSync(`${sources}/lol-llvm-22.list`, 'deb https://apt.llvm.org/noble/ x main\n');
    writeFileSync(`${sources}/ubuntu.sources`, 'URIs: mirror+file:/etc/apt/apt-mirrors.txt\n');
    writeFileSync(join(dir, 'mirrors'), 'http://azure.example/ubuntu\nhttps://archive.example\n');
    for (const hook of ['man-db', 'needrestart']) writeFileSync(join(dir, hook), '');
    if (o.cached !== undefined) {
      mkdirSync(debs as string);
      for (const name of o.cached) writeFileSync(`${debs}/${name}`, '');
    }
    const count = join(dir, 'count');
    writeFileSync(count, '');
    const f = fakes({
      sudo: 'exec "$@"',
      'apt-get': `case "$*" in
  *State::Lists*) for p in ninja-build clang-19; do [ -e '${debs}/'$p.deb ] || exit 100; done; exit ${o.broken ? 1 : 0} ;;
  *update) echo x >> '${count}'; [ "$(wc -l < '${count}')" -gt ${o.updateFailures ?? 0} ] ;;
  *--download-only*) [ "$(wc -l < '${count}')" -gt ${o.updateFailures ?? 0} ] || exit 100; : > '${archives}/clang-19.deb' ;;
esac`,
      sleep: '',
    });
    const r = await run(['bash', script, ...packages], {
      env: {
        PATH: `${f.dir}:${process.env['PATH']}`,
        APT_SOURCES_DIR: sources,
        APT_KEYRINGS_DIR: join(dir, 'keyrings'),
        APT_ARCHIVES: archives,
        APT_MIRRORS: join(dir, 'mirrors'),
        MAN_DB_TRIGGER: join(dir, 'man-db'),
        NEEDRESTART_HOOK: join(dir, 'needrestart'),
        LOL_APT_DEBS: debs,
      },
    });
    return {
      ...r,
      dir,
      calls: f.calls().filter((c) => !c.startsWith('sudo ')),
      sources: readdirSync(sources as string).sort(),
      debs: existsSync(debs as string) ? readdirSync(debs as string).sort() : [],
      mirrors: readFileSync(join(dir, 'mirrors'), 'utf8'),
      hooks: ['man-db', 'needrestart'].filter((hook) => existsSync(join(dir, hook))),
    };
  }

  test('nothing cached: downloaded, kept for the next run, installed', async () => {
    const r = await apt();
    expect(r.code).toBe(0);
    expect(r.calls).toEqual([
      `${get} ${strict}`,
      `${install} --download-only ninja-build clang-19`,
      `${install} ninja-build clang-19`,
    ]);
    expect(r.debs).toEqual(['clang-19.deb']);
    expect(r.sources).toEqual(['ubuntu.sources']); // what these packages do not come from is gone
    expect(r.mirrors).toContain('azure');
  });

  test('cached packages go in without a mirror', async () => {
    const r = await apt({ cached: ['clang-19.deb', 'libz.deb', 'ninja-build.deb'] });
    expect(r.code).toBe(0);
    expect(r.calls).toHaveLength(1);
    expect(r.hooks).toEqual([]); // what only a machine that lives on needs
    expect(r.calls[0]).toMatch(
      / -o Dir::State::Lists=\S+ \S+clang-19\.deb \S+libz\.deb \S+ninja-build\.deb ninja-build clang-19$/,
    );
  });

  test.each([
    { cached: ['clang-19.deb', 'ninja-build.deb'], broken: true }, // for another image, say
    { cached: ['ninja-build.deb'] }, // one asked for is missing
  ])('cached packages that do not install are dropped and fetched anew: %j', async (o) => {
    const r = await apt(o);
    expect(r.code).toBe(0);
    expect(r.calls.at(-1)).toBe(`${install} ninja-build clang-19`);
    expect(r.debs).toEqual(['clang-19.deb']);
  });

  test('a failed update is tried twice more, past the first mirror, then the step fails', async () => {
    const twice = await apt({ updateFailures: 2 });
    expect(twice.code).toBe(0);
    expect(twice.calls.filter((c) => c.endsWith(' update'))).toHaveLength(3);
    expect(twice.mirrors).toBe('https://archive.example\n');
    const never = await apt({ updateFailures: 9 });
    expect(never.code).not.toBe(0);
    expect(never.calls.filter((c) => c.endsWith(' update'))).toHaveLength(3);
    expect(never.calls.some((c) => c.includes(' install '))).toBe(false);
    expect(never.stderr).toContain('apt-tools: apt-get update failed 3 times');
  });

  test('a GCC that Ubuntu 24.04 lacks comes from its toolchain archive, bound to the key in this tree', async () => {
    const there = await apt({}, ['g++-14']);
    expect(there.sources).toEqual(['ubuntu.sources']);
    const r = await apt({}, ['g++-16']);
    expect({ code: r.code, sources: r.sources }).toEqual({
      code: 0,
      sources: ['lol-toolchain.list', 'ubuntu.sources'],
    });
    const key = join(r.dir, 'keyrings/lol-toolchain.asc');
    expect(readFileSync(join(r.dir, 'sources/lol-toolchain.list'), 'utf8')).toStartWith(
      `deb [signed-by=${key}] https://ppa.launchpadcontent.net/ubuntu-toolchain-r/`,
    );
    expect(readFileSync(key, 'utf8')).toBe(
      readFileSync(join(root, 'ci/ubuntu-toolchain-r.asc'), 'utf8'),
    );
  });

  test('--key names what is asked for, how, and for which image; it installs nothing', async () => {
    const key = async (image: string, ...packages: string[]): Promise<string> => {
      const f = fakes({ sudo: 'exit 9', 'apt-get': 'exit 9' });
      const env = { PATH: `${f.dir}:${process.env['PATH']}`, ImageVersion: image };
      const r = await run(['bash', script, '--key', ...packages], { env });
      expect({ code: r.code, calls: f.calls() }).toEqual({ code: 0, calls: [] });
      return r.stdout.trim();
    };
    const mold = await key('1', 'mold');
    expect(mold).toMatch(/^apt-[0-9a-f]{64}$/);
    expect(await key('1', 'mold')).toBe(mold);
    expect(await key('2', 'mold')).not.toBe(mold);
    expect(await key('1', 'mold', 'ccache')).not.toBe(mold);
  });

  // A key that nothing reads until the next cold run is a key that nothing proved.
  test('--key is another one after a change to a file the install reads', async () => {
    const files = ['apt-tools.sh', 'llvm-apt.sh', 'ubuntu-toolchain-r.asc'];
    const dir = mkdtempSync(join(scratch, 'apt-key-'));
    for (const file of files) copyFileSync(join(root, 'ci', file), join(dir, file));
    const key = async () =>
      (await run(['bash', join(dir, 'apt-tools.sh'), '--key', 'g++-16'])).stdout.trim();
    const keys = [await key()];
    for (const file of files) {
      appendFileSync(join(dir, file), '\n# changed\n');
      keys.push(await key());
    }
    expect(new Set(keys).size).toBe(files.length + 1);
  });

  test('the build legs install through it', () => {
    expect(step(jobBody(ci, 'build'), 'Install tools')).toContain('ci/apt-tools.sh');
    expect(ci).not.toMatch(/apt-get (update|install)/);
  });
});

describe('ci/llvm-apt.sh', () => {
  const script = join(root, 'ci', 'llvm-apt.sh');
  const pinned = '6084F3CF814B57C1CF12EFD515CF4D18AF4F7421';
  const suite = 'llvm-toolchain-noble-22';

  /** `keys`: the primary keys in what apt.llvm.org sends; `sources`: files there before. */
  async function add(
    keys: readonly string[],
    sources: Record<string, string> = {},
    etc = '',
    curl = '',
  ) {
    const dir = etc || mkdtempSync(join(scratch, 'llvm-'));
    mkdirSync(join(dir, 'sources.list.d'), { recursive: true });
    for (const [name, text] of Object.entries(sources))
      writeFileSync(join(dir, 'sources.list.d', name), text);
    writeFileSync(join(dir, 'os-release'), 'VERSION_CODENAME=noble\n');
    const f = fakes({
      sudo: 'exec "$@"',
      curl: `${curl}\nfor to; do :; done; printf '%s\\n' ${keys.join(' ')} > "$to"`,
      // The colon records of each key: a primary one and its subkey.
      gpg: `for file; do :; done; while read -r k; do printf 'pub:::\\nfpr:::::::::%s:\\nsub:::\\nfpr:::::::::SUB:\\n' "$k"; done < "$file"`,
    });
    const env = {
      PATH: `${f.dir}:${process.env['PATH']}`,
      APT_ETC_DIR: dir,
      OS_RELEASE: join(dir, 'os-release'),
    };
    const r = await run(['bash', script, '22'], { env });
    const list = join(dir, 'sources.list.d', 'lol-llvm-22.list');
    const fetched = f.calls().some((c) => c.startsWith('curl '));
    return { ...r, dir, fetched, list: existsSync(list) ? readFileSync(list, 'utf8') : undefined };
  }

  test('the repository is bound to the pinned key; a second run changes nothing', async () => {
    const first = await add([pinned]);
    expect(first.code).toBe(0);
    expect(first.list).toBe(
      `deb [signed-by=${first.dir}/keyrings/lol-llvm.asc] https://apt.llvm.org/noble/ ${suite} main\n`,
    );
    const second = await add(['OTHER'], {}, first.dir);
    expect({ code: second.code, fetched: second.fetched }).toEqual({ code: 0, fetched: false });
    // Not when somebody put a second key beside it since.
    writeFileSync(join(first.dir, 'keyrings/lol-llvm.asc'), `${pinned}\nOTHER\n`);
    expect((await add([pinned], {}, first.dir)).fetched).toBe(true);
  });

  test('a suite that is not there adds nothing: apt would fail on it from then on', async () => {
    const r = await add([pinned], {}, '', 'case "$*" in */Release*) exit 22 ;; esac');
    expect({ code: r.code, list: r.list }).toEqual({ code: 1, list: undefined });
    expect(r.stderr).toContain(`no ${suite}: nothing added`);
  });

  test('another key, or a second one beside the pinned, adds nothing', async () => {
    for (const keys of [['OTHER'], [pinned, 'OTHER'], []]) {
      const r = await add(keys);
      expect({ keys, code: r.code, list: r.list }).toEqual({ keys, code: 1, list: undefined });
      expect(r.stderr).toContain('nothing added');
    }
  });

  test.each([true, false])(
    'without gpg it is installed first (apt gives it: %p)',
    async (given) => {
      const dir = mkdtempSync(join(scratch, 'llvm-'));
      writeFileSync(join(dir, 'os-release'), 'VERSION_CODENAME=noble\n');
      // PATH holds what the script uses and no gpg, whatever this machine has.
      const tools = join(dir, 'tools');
      mkdirSync(tools);
      for (const tool of 'bash sh awk cat chmod cp grep install mkdir mktemp rm tee'.split(' '))
        symlinkSync(Bun.which(tool) ?? tool, join(tools, tool));
      const gpg = join(dir, 'gpg');
      writeFileSync(gpg, `#!/bin/sh\nprintf 'pub:::\\nfpr:::::::::${pinned}:\\n'\n`, {
        mode: 0o755,
      });
      const f = fakes({
        sudo: 'exec "$@"',
        curl: 'for to; do :; done; echo key > "$to"',
        'apt-get': given ? `case "$*" in *gnupg) cp '${gpg}' '${tools}' ;; esac` : 'exit 100',
      });
      const r = await run(['bash', script, '22'], {
        env: { PATH: `${f.dir}:${tools}`, APT_ETC_DIR: dir, OS_RELEASE: join(dir, 'os-release') },
      });
      const added = existsSync(join(dir, 'sources.list.d', 'lol-llvm-22.list'));
      expect({ code: r.code, added }).toEqual({ code: given ? 0 : 1, added: given });
      expect(r.stderr).toContain(given ? '' : 'gpg is missing and could not be installed');
    },
  );

  test("somebody else's entry for the suite is named, not taken for checked", async () => {
    const line = `deb https://apt.llvm.org/noble/ ${suite} main\n`;
    const r = await add([pinned], { 'theirs.list': line });
    expect(r.code).toBe(1);
    expect(r.stderr).toContain(`theirs.list has ${suite} already`);
    const stanza = `Types: deb\nURIs: https://apt.llvm.org/noble/\nSuites: ${suite}\nComponents: main\n`;
    expect((await add([pinned], { 'theirs.sources': stanza })).code).toBe(1);
    // What apt does not read is nobody's.
    for (const [name, text] of [
      ['off.list', `# ${line}`],
      ['theirs.list.save', line],
      ['off.sources', `Types: deb\nSuites: other\n\nEnabled: no\n${stanza}`],
      ['off2.sources', `${stanza}enabled:  Off\n`],
    ] as const)
      expect({ name, code: (await add([pinned], { [name]: text })).code }).toEqual({
        name,
        code: 0,
      });
  });
});

test('bin/setup says of a bun that is not on PATH where it is, not to install it again', async () => {
  if (process.platform === 'darwin') return; // there it names Homebrew's
  const dir = mkdtempSync(join(scratch, 'no-bun-'));
  const tools = join(dir, 'tools');
  mkdirSync(tools);
  for (const tool of ['bash', 'dirname', 'head', 'sed', 'sort'])
    symlinkSync(Bun.which(tool) ?? '', join(tools, tool));
  const setup = () => run(['bash', 'bin/setup'], { cwd: root, env: { PATH: tools, HOME: dir } });
  const none = await setup();
  expect(none).toMatchObject({ code: 75, stderr: expect.stringContaining('bun.sh/install') });
  mkdirSync(join(dir, '.bun/bin'), { recursive: true });
  writeFileSync(join(dir, '.bun/bin/bun'), '', { mode: 0o755 });
  const hidden = await setup();
  expect(hidden.code).toBe(75);
  expect(hidden.stderr).toContain(`export PATH="${dir}/.bun/bin:$PATH"`);
  expect(hidden.stderr).not.toContain('bun.sh/install');
});

// vcpkg looks up a version in the files its clone has checked out: one that only fetched the new
// baseline ended every configure with "no version database entry for tomlplusplus at 3.5.3".
test('bin/setup moves an older vcpkg clone to the baseline, and its tool with it', async () => {
  const dir = mkdtempSync(join(scratch, 'setup-'));
  const checkout = join(dir, 'lol');
  const vcpkg = join(dir, 'vcpkg');
  for (const made of [join(checkout, 'bin'), vcpkg]) mkdirSync(made, { recursive: true });
  for (const file of ['bin/setup', 'bin/lib.sh', 'package.json'])
    writeFileSync(join(checkout, file), read(file));
  const path = process.env['PATH'] ?? '';
  const git = async (...args: string[]) => {
    const who = ['-c', 'user.name=t', '-c', 'user.email=t@example.com'];
    const r = await run(['git', ...who, ...args], {
      cwd: vcpkg,
      env: { PATH: path, HOME: dir, GIT_CONFIG_NOSYSTEM: '1' },
    });
    if (r.code !== 0) throw new Error(r.stderr);
    return r.stdout.trim();
  };
  await git('init', '-q');
  writeFileSync(join(vcpkg, 'vcpkg'), '', { mode: 0o755 });
  writeFileSync(join(vcpkg, 'bootstrap-vcpkg.sh'), 'bootstrapped\n', { mode: 0o755 });
  await git('add', '.');
  await git('commit', '-qm', 'old');
  const old = await git('rev-parse', 'HEAD');
  await git('commit', '-qm', 'new', '--allow-empty');
  const baseline = await git('rev-parse', 'HEAD');
  writeFileSync(join(checkout, 'vcpkg.json'), `{ "builtin-baseline": "${baseline}" }`);
  const f = fakes({
    cmake: 'echo cmake version 3.31.6',
    bun: 'echo 99.0.0',
    bootstrapped: ':',
    'g++-14': 'cat >/dev/null', // what it is given to compile: unread, the pipe breaks at times
    sudo: `[ "$1" = -n ] || exec "$@"`,
    'apt-get': ':',
    [`clang-tidy-${TIDY_MAJOR}`]: `echo 'LLVM version ${TIDY_MAJOR}.1.0'`,
    ...Object.fromEntries(['ninja', 'zip', 'unzip', 'pkg-config'].map((tool) => [tool, ':'])),
  });
  const setup = () =>
    run(['bash', join(checkout, 'bin/setup')], {
      cwd: dir,
      env: {
        ...{ PATH: `${f.dir}:${path}`, HOME: dir, CXX: 'g++-14' },
        ...{ VCPKG_ROOT: vcpkg, GITHUB_ACTIONS: 'true' },
      },
    });
  const bootstraps = () => f.calls().filter((call) => call.startsWith('bootstrapped')).length;

  await git('reset', '-q', '--hard', old);
  const moved = await setup();
  expect({ code: moved.code, err: moved.stderr }).toMatchObject({ code: 0 });
  expect({ head: await git('rev-parse', 'HEAD'), runs: bootstraps() }).toEqual({
    head: baseline,
    runs: 1,
  });
  expect((await setup()).code).toBe(0); // and a newer one stays as it is
  expect(bootstraps()).toBe(1);

  // On somebody's Ubuntu, no runner of CI's, it installs what builds are slow without.
  if (process.platform === 'linux') {
    mkdirSync(join(checkout, 'web'), { recursive: true });
    writeFileSync(join(dir, 'os-release'), 'ID=ubuntu\n');
    const here = join(dir, 'tools'); // everything it calls, and neither ccache nor mold
    mkdirSync(here);
    for (const tool of 'bash cat curl dirname git grep head mkdir mktemp rm sed sh sort tar timeout'.split(
      ' ',
    ))
      symlinkSync(Bun.which(tool) ?? '', join(here, tool));
    const fresh = await run(['bash', join(checkout, 'bin/setup')], {
      cwd: dir,
      env: {
        ...{ PATH: `${f.dir}:${here}`, HOME: dir, CXX: 'g++-14', VCPKG_ROOT: vcpkg },
        OS_RELEASE: join(dir, 'os-release'),
        GITHUB_ACTIONS: '', // set where CI runs this
      },
    });
    expect({ code: fresh.code, err: fresh.stderr }).toMatchObject({ code: 0 });
    expect(f.calls().filter((call) => call.startsWith('apt-get'))).toEqual([
      'apt-get update',
      'apt-get install -y ccache mold',
    ]);
  }

  await git('reset', '-q', '--hard', old);
  await git('commit', '-qm', 'my own', '--allow-empty');
  const mine = await git('rev-parse', 'HEAD');
  const refused = await setup();
  expect(refused.code).toBe(75);
  expect(refused.stderr).toContain(`git -C ${vcpkg} checkout ${baseline}`);
  expect(await git('rev-parse', 'HEAD')).toBe(mine);
});

describe("bin/setup installs CI's clang-tidy on Ubuntu (#208)", () => {
  const update = 'apt-get update';
  const install = `apt-get install -y clang-tidy-${TIDY_MAJOR}`;

  /** A box without it; `fail` breaks the command that begins so. */
  function box({ id = 'ubuntu', password = false, fail = '' } = {}) {
    const dir = mkdtempSync(join(scratch, 'tidy-'));
    writeFileSync(join(dir, 'os-release'), `ID=${id}\nVERSION_CODENAME=noble\n`);
    const tidy = `[ -f '${dir}/installed' ] && echo 'LLVM version ${TIDY_MAJOR}.1.0' || echo 'LLVM version 19.1.1'`;
    const f = fakes({
      sudo: `[ "$1" = -n ] && exit ${password ? 1 : 0}\nexec "$@"`,
      curl: `for to; do :; done; echo key > "$to"`,
      gpg: `printf 'pub:::\\nfpr:::::::::%s:\\n' ${fail === 'ci/llvm-apt.sh' ? 'OTHER' : '6084F3CF814B57C1CF12EFD515CF4D18AF4F7421'}`,
      'apt-get': `case "apt-get $*" in
  '${fail}') exit 100 ;;
  '${install}') ${fail === 'tidy_ok' ? ':' : `: > '${dir}/installed'`} ;;
esac`,
      [`clang-tidy-${TIDY_MAJOR}`]: `[ -f '${dir}/installed' ] || exit 127\n${tidy}`,
      'clang-tidy': tidy,
    });
    const env = {
      PATH: `${f.dir}:${process.env['PATH']}`,
      APT_ETC_DIR: dir,
      OS_RELEASE: join(dir, 'os-release'),
    };
    const setup = 'set -euo pipefail; source bin/lib.sh; need_tidy; echo ready';
    return {
      setup: () => run(['bash', '-c', setup, 'bin/setup'], { cwd: root, env }),
      asked: () => f.calls().filter((c) => /^(apt-get|curl|sudo) /.test(c)),
    };
  }

  test('once: with it there, neither apt nor sudo is called', async () => {
    const b = box();
    expect(await b.setup()).toMatchObject({ code: 0, stdout: 'ready\n' });
    const asked = b.asked();
    expect(asked.filter((c) => c.startsWith('apt-get'))).toEqual([update, install]);
    expect(await b.setup()).toMatchObject({ code: 0, stdout: 'ready\n', stderr: '' });
    expect(b.asked()).toEqual(asked);
  });

  test.each(['ci/llvm-apt.sh', update, install, 'tidy_ok'])(
    '%s fails: named, 75, and nothing after it',
    async (fail) => {
      const b = box({ fail });
      const r = await b.setup();
      expect(r).toMatchObject({ code: 75, stdout: '' });
      expect(r.stderr).toMatch(new RegExp(`^bin/setup: no clang-tidy .*${fail}.* failed`, 'm'));
      const steps = ['ci/llvm-apt.sh', update, install, 'tidy_ok'].indexOf(fail);
      expect(b.asked().filter((c) => c.startsWith('apt-get'))).toHaveLength(Math.min(steps, 2));
    },
  );

  test.each([{ id: 'debian' }, { password: true }])(
    'a note with the commands, and nothing touched, for %j',
    async (on) => {
      const b = box(on);
      const r = await b.setup();
      expect(r).toMatchObject({ code: 0, stdout: 'ready\n' });
      expect(r.stderr).toContain(
        `ci/llvm-apt.sh ${TIDY_MAJOR} && sudo ${update} && sudo ${install}`,
      );
      expect(b.asked().filter((c) => c !== 'sudo -n true')).toEqual([]);
    },
  );
});

// Failure first: a machine set up without ccache compiled all of lol in every new tree, past the limit
// bin/check gives one build, and said no more than "optional".
describe('bin/setup installs ccache and mold on Ubuntu', () => {
  const install = (tools: string): string => `apt-get install -y ${tools}`;

  /** What is asked of apt on a box that has `there`, and how it ends. */
  async function setup({ id = 'ubuntu', password = false, there = [] as string[], red = false }) {
    const dir = mkdtempSync(join(scratch, 'speed-'));
    writeFileSync(join(dir, 'os-release'), `ID=${id}\n`);
    const f = fakes({
      sudo: `[ "$1" = -n ] && exit ${password ? 1 : 0}\nexec "$@"`,
      'apt-get': `exit ${red ? 100 : 0}`,
      ...Object.fromEntries(there.map((tool) => [tool, ''])),
    });
    for (const tool of ['bash', 'grep'])
      if (!existsSync(join(f.dir, tool))) symlinkSync(Bun.which(tool) ?? '', join(f.dir, tool));
    const r = await run(
      ['bash', '-c', 'set -euo pipefail; source bin/lib.sh; need_speed; echo ready', 'bin/setup'],
      { cwd: root, env: { PATH: f.dir, OS_RELEASE: join(dir, 'os-release') } },
    );
    return { ...r, apt: f.calls().filter((c) => c.startsWith('apt-get')) };
  }

  test('what is missing of the two, and nothing when neither is', async () => {
    expect(await setup({})).toMatchObject({
      code: 0,
      stdout: 'ready\n',
      apt: ['apt-get update', install('ccache mold')],
    });
    expect((await setup({ there: ['mold'] })).apt.at(-1)).toBe(install('ccache'));
    expect(await setup({ there: ['ccache', 'mold'] })).toMatchObject({
      code: 0,
      stderr: '',
      apt: [],
    });
  });

  test.each([{ id: 'debian' }, { password: true }, { red: true }])(
    'a note, and the setup goes on, for %j',
    async (on) => {
      const r = await setup(on);
      expect(r).toMatchObject({ code: 0, stdout: 'ready\n' });
      expect(r.stderr).toContain('bin/setup: optional ccache mold not found: builds work, slower');
    },
  );
});

describe('the nightly reaches someone (CI7)', () => {
  const script = join(root, 'ci', 'nightly-watch.sh');
  const TITLE = 'CI: the nightly full gate is red or missing';
  const now = Date.parse('2026-12-21T12:00:00Z') / 1000;

  /** `lastNightly`: gh run list's answer; `openIssue`: the number of an open nightly issue. */
  async function watch(event: string, result: string, lastNightly: string, openIssue = '') {
    const f = fakes({
      gh: `case "$1 $2" in
  "run list") printf '%s\\n' '${lastNightly}' ;;
  "issue list") printf '%s\\n' '${openIssue}' ;;
esac`,
    });
    const r = await run(['bash', script], {
      env: {
        PATH: `${f.dir}:${process.env['PATH']}`,
        EVENT: event,
        RESULT: result,
        GITHUB_REPOSITORY: 'o/r',
        RUN_URL: 'https://example.com/run/1',
        NOW: String(now),
      },
    });
    return { ...r, calls: f.calls() };
  }

  const writes = (calls: readonly string[]): string[] =>
    calls.filter((c) => /^gh issue (create|comment)/.test(c));

  test('a red nightly opens the issue, or comments on the open one', async () => {
    const red = await watch('schedule', 'failure', '');
    expect(red.code).toBe(0);
    expect(writes(red.calls)).toHaveLength(1);
    expect(writes(red.calls)[0]).toContain(`gh issue create -R o/r --title ${TITLE}`);
    expect(writes(red.calls)[0]).toContain('https://example.com/run/1');
    expect(writes(red.calls)[0]).toContain('`bin/ci-failures --run 1` names the causes');
    const again = await watch('workflow_dispatch', 'cancelled', '', '42');
    expect(writes(again.calls)[0]).toStartWith('gh issue comment 42 -R o/r --body');
  });

  test('a green nightly files nothing', async () => {
    expect(writes((await watch('schedule', 'success', '')).calls)).toEqual([]);
  });

  test('a push notices a nightly that has not run for 36 h, or never ran', async () => {
    const fresh = await watch('push', 'success', '2026-12-21T03:17:00Z success https://x/9');
    expect(writes(fresh.calls)).toEqual([]);
    const stale = await watch('push', 'success', '2026-12-19T03:17:00Z success https://x/8');
    expect(writes(stale.calls)[0]).toContain('last ran 2026-12-19T03:17:00Z');
    const never = await watch('push', 'success', '');
    expect(writes(never.calls)[0]).toContain('no nightly run');
    // A red one already filed its own issue when it ended.
    const red = await watch('push', 'success', '2026-12-21T03:17:00Z failure https://x/9');
    expect(writes(red.calls)).toEqual([]);
  });

  test('an unknown event is a usage error', async () => {
    expect((await watch('pull_request', 'success', '')).code).toBe(64);
  });

  test('ci.yml: dispatchable by hand, and the watch job runs on main only, with issue rights', () => {
    expect(ci).toMatch(/^ {2}workflow_dispatch:/m);
    const nightly = jobBody(ci, 'nightly');
    expect(nightly).toContain("github.ref == 'refs/heads/main'");
    expect(nightly).toContain('issues: write');
    expect(nightly).toContain('run: ci/nightly-watch.sh');
    expect(nightly).toContain("needs.fuzz.result == 'success' || needs.fuzz.result == 'skipped'");
  });
});

describe('ci.yml: the legs come from the scope (CI5, CI24-CI27)', () => {
  test('the build matrix is what changes chose; no legs is a skip, a dead changes job is red', () => {
    const build = jobBody(ci, 'build');
    expect(build).toContain(`include: ${expr('fromJSON(needs.changes.outputs.legs)')}`);
    expect(build).toContain("needs.changes.outputs.legs != '[]'");
    expect(jobBody(ci, 'changes')).toContain('bun scripts/ci-scope.ts');
    const check = jobBody(ci, 'check');
    expect(check).toContain(`[[ $BUILD == skipped && $LEGS == '[]' ]] && exit 0`);
    expect(jobBody(ci, 'macos')).toContain("needs.changes.outputs.macos != '[]'");
    expect(check).toContain(`MACOS_LEGS: ${expr('needs.changes.outputs.macos')}`);
    expect(check).toContain('[[ $CHANGES == success ]] ||');
  });

  test('the lint job waits for nothing, runs on every change, and is never skipped but to warm caches', () => {
    const lint = jobBody(ci, 'lint');
    expect(lint).not.toMatch(/^ {4}needs:/m);
    expect(lint).toContain(`if: ${expr('!inputs.warm')}`);
    expect(lint).not.toMatch(/vcpkg|apt-tools|bin\/setup/);
  });

  test('red lint ends a pull request run, and a green one waits for nothing', () => {
    const jobs = (Bun.YAML.parse(ci) as { jobs: Record<string, { needs?: string | string[] }> })
      .jobs;
    expect(jobs['stop']?.needs).toBe('lint');
    const stop = jobBody(ci, 'stop');
    expect(stop).toContain("failure() && github.event_name == 'pull_request'");
    expect(stop).toContain('github.event.pull_request.head.repo.full_name == github.repository');
    expect(stop).toMatch(/^ {6}actions: write\b/m);
    expect(stop).toContain('gh run cancel "$GITHUB_RUN_ID"');
    const waits = Object.keys(jobs).filter((id) => [jobs[id]?.needs ?? []].flat().includes('stop'));
    expect(waits).toEqual([]);
  });

  /** The required check's exit code for these job results. */
  async function verdict(over: Record<string, string>): Promise<number> {
    const body = jobBody(ci, 'check').split('run: |\n')[1] ?? '';
    const green = {
      LINT: 'success',
      CHANGES: 'success',
      BUILD: 'success',
      MACOS: 'success',
      WEB: 'success',
      WEB_VERDICT: 'success',
      GUARD: 'success',
      ACTION: 'success',
      FORK: 'false',
      WARM: 'false',
      LEGS: '[{"name":"gcc-14-1"},{"name":"bench"}]',
      WEB_LEGS: '[{}]',
      MACOS_LEGS: '[{}]',
      WHY: '',
      TAKEN: '',
      GITHUB_EVENT_NAME: 'pull_request',
    };
    return (await run(['bash', '-e', '-c', body], { env: { ...green, ...over } })).code;
  }

  // Failure first: with always() the check of a superseded run waited 61 s for a runner, and the
  // push that had superseded it waited for that run to end (runs 51817710685 and 51817731419).
  test('check: grades red jobs too, and holds no runner in a run that was cancelled', () => {
    expect(jobBody(ci, 'check')).toContain(`if: ${expr('!cancelled()')}`);
  });

  test('check: red when any job is not green, whatever the others say', async () => {
    expect(await verdict({})).toBe(0);
    const jobs = ['LINT', 'CHANGES', 'BUILD', 'MACOS', 'WEB', 'WEB_VERDICT', 'GUARD', 'ACTION'];
    for (const job of jobs)
      for (const result of ['failure', 'cancelled', 'skipped', ''])
        expect({ job, result, code: await verdict({ [job]: result }) }).toEqual({
          job,
          result,
          code: 1,
        });
  });

  test('check: what may be skipped, and when', async () => {
    const noMacos = { MACOS: 'skipped', MACOS_LEGS: '[]' };
    const noLeg = { ...noMacos, BUILD: 'skipped', LEGS: '[]' };
    const noWeb = { WEB: 'skipped', WEB_VERDICT: 'skipped', WEB_LEGS: '[]' };
    expect(await verdict(noLeg)).toBe(0);
    expect(await verdict(noWeb)).toBe(0);
    // The bench alone: macOS builds what GCC's legs do, and nothing else.
    expect(await verdict({ ...noMacos, LEGS: '[{"name":"bench"}]' })).toBe(0);
    expect(await verdict({ ...noMacos, BUILD: 'skipped', LEGS: '[{"name":"bench"}]' })).toBe(1);
    // By hand beside a pull request's run: macOS's other tests, and no GCC leg that had to ask for them.
    expect(await verdict({ LEGS: '[{"name":"gcc-16-1"}]' })).toBe(0);
    expect(await verdict({ LEGS: '[{"name":"gcc-16-1"}]', MACOS: 'skipped' })).toBe(1);
    expect(await verdict({ ...noLeg, ...noWeb })).toBe(0);
    // A red web leg is red also when no C++ leg ran.
    expect(await verdict({ ...noLeg, WEB: 'failure' })).toBe(1);
    expect(await verdict({ ACTION: 'skipped', FORK: 'true' })).toBe(0); // it starts nothing there
    expect(await verdict({ GUARD: 'skipped', GITHUB_EVENT_NAME: 'push' })).toBe(0);
    const warm = { ...noWeb, WARM: 'true', LINT: 'skipped', ACTION: 'skipped', GUARD: 'skipped' };
    expect(await verdict({ ...warm, GITHUB_EVENT_NAME: 'push' })).toBe(0);
    expect(await verdict({ ...warm, GITHUB_EVENT_NAME: 'push', BUILD: 'failure' })).toBe(1);
  });
});

describe('the vcpkg clone is cached by baseline (CI10, issue #127)', () => {
  const build = jobBody(ci, 'build');
  const paths = (name: string): string =>
    step(build, name).split('path: |')[1]?.split('key:')[0] ?? '';

  test('restored and saved under the same paths and key, never with build trees', () => {
    const restore = paths('Restore vcpkg clone');
    // Not the directory's own name: actions/cache then packs all of it, whatever the "!" lines say,
    // and every leg fetched 180 MB of build trees (517 MB on Linux, 333 on macOS).
    expect(restore).toContain('~/.cache/lol-vcpkg/*\n');
    expect(ci).not.toMatch(/lol-vcpkg\n/);
    for (const dir of ['buildtrees', 'packages', 'downloads'])
      expect(restore).toContain(`!~/.cache/lol-vcpkg/${dir}`);
    expect(paths('Save vcpkg clone')).toBe(restore);
    const key = `key: vcpkg-clone-linux-${expr('steps.keys.outputs.baseline')}`;
    expect(step(build, 'Restore vcpkg clone')).toContain(key);
    expect(step(build, 'Save vcpkg clone')).toContain(key);
  });

  test('the release build clones vcpkg whole, with retries, into a cached root', () => {
    const musl = read('ci/build-musl.sh');
    expect(musl).not.toMatch(/git clone [^\n]*--filter/);
    expect(musl).toContain('retry git clone --quiet https://github.com/microsoft/vcpkg');
    expect(musl).toContain('timeout 300 "$@"');
    expect(step(jobBody(release, 'build'), 'Restore vcpkg clone')).toContain('.vcpkg-root');
  });
});

describe("clang-tidy's results are cached per leg (CI4)", () => {
  const build = jobBody(ci, 'build');
  const shards = parseLegs(ci).filter((l) => l.name.startsWith('tidy-'));

  test('the nightly and a run by hand read no stored result: a wrong one is gone in a day', () => {
    expect(build).toContain(
      `TIDY_READS: ${expr("startsWith(matrix.name, 'tidy') && github.event_name != 'schedule' && github.event_name != 'workflow_dispatch'")}`,
    );
    // Every restore into the cache, whatever its name; and what such a run finds is saved.
    const restores = build
      .split(/\n\s+- (?=name:|uses:)/)
      .filter((s) => s.includes('actions/cache/restore') && s.includes('lol-tidy'));
    expect(restores.length).toBe(2 * shards.length);
    for (const s of restores) expect(s).toContain("if: env.TIDY_READS == 'true'");
    for (const name of ['Count new clang-tidy results', 'Save clang-tidy results'])
      expect(step(build, name)).toContain("if: always() && env.TIDY_LEG == 'true'");
  });

  test("each tidy leg restores every shard's results of main and of its own branch", () => {
    for (const { name } of shards) {
      const k = name.replace('tidy-', '');
      const mains = step(build, `Restore main's clang-tidy results (${k})`);
      expect(mains).toContain(`restore-keys: ${name}-main- `);
      const own = step(build, `Restore this branch's clang-tidy results (${k})`);
      expect(own).toContain(`restore-keys: "${name}-${expr('env.TIDY_OWNER')}-"`);
    }
  });

  test('a red leg saves its clean files; the key is new in every run', () => {
    const save = step(build, 'Save clang-tidy results');
    expect(save).toContain('if: always() && ');
    // cache-prune.yml's lineage: the key without a trailing run of 40 or more hex digits.
    const key = /key: (.*)$/m.exec(save)?.[1] ?? '';
    const filled = key
      .replace(expr('matrix.name'), 'tidy-1')
      .replace(expr('env.TIDY_OWNER'), 'pr12')
      .replace(expr('github.sha'), 'a'.repeat(40))
      .replace(expr('github.run_id'), '50898140719')
      .replace(expr('github.run_attempt'), '1');
    expect(filled).toMatch(/^tidy-1-pr12-[0-9a-f]{40,}$/);
  });

  /** The step's `new=<n>`, with `added` results made since the restore. */
  async function counted(added: readonly string[]): Promise<string> {
    const body = step(build, 'Count new clang-tidy results').split('run: |')[1] ?? '';
    const home = mkdtempSync(join(scratch, 'tidy-'));
    const cache = join(home, '.cache', 'lol-tidy');
    mkdirSync(cache, { recursive: true });
    writeFileSync(join(cache, 'old'), '');
    writeFileSync(join(home, 'tidy-restored'), `${join(cache, 'old')}\n`);
    for (const name of added) writeFileSync(join(cache, name), '');
    const out = join(home, 'out');
    const env = { HOME: home, RUNNER_TEMP: home, GITHUB_OUTPUT: out };
    const r = await run(['bash', '-e', '-c', body], { env });
    expect(r.stderr).toBe('');
    return readFileSync(out, 'utf8').trim();
  }

  test('nothing new, nothing saved', async () => {
    expect(await counted([])).toBe('new=0');
    expect(await counted(['a', 'b'])).toBe('new=2');
  });
});

// A key that leaves one out hits the archives of before the change "exactly": every run then builds
// the packages anew and saves none.
test('the key of the packages names all that decides them: manifest, ports and triplets', () => {
  const hashes = [...ci.matchAll(/key: vcpkg-(?!clone).*hashFiles\((.*?)\) \}\}/g)];
  expect(hashes.length).toBe(3); // the build legs, macOS, the fuzz run
  for (const [, files = ''] of hashes) {
    for (const f of ['vcpkg.json', 'vcpkg-configuration.json', 'vcpkg-ports/**'])
      expect(files).toContain(`'${f}'`);
    expect(files).toMatch(/'ci\/triplets\/(\*\*|arm64-osx\.cmake)'/);
  }
});

// Failure first: every Linux leg fetched a CMake for vcpkg from github.com, past the three tries of
// one (53086723606). The machine's own can change with its image, and with it every package.
test('vcpkg fetches no tool of its own on Linux, and the CMake it takes is in the key of the packages', () => {
  const linux = jobIds(ci)
    .map((id) => jobBody(ci, id))
    .filter((body) => /key: vcpkg-(?!clone)/.test(body) && !body.includes('runs-on: macos'));
  expect(linux.length).toBe(2); // the build legs and the fuzz run
  for (const body of linux) {
    expect(body).toMatch(/^ {6}VCPKG_FORCE_SYSTEM_BINARIES: 1\b/m);
    expect(body).toMatch(/echo "cmake=\$\(cmake --version /);
    expect(body).toMatch(
      /key: vcpkg-(?!clone)[^\n]*-cmake\$\{\{ steps\.keys\.outputs\.cmake \}\}-/,
    );
  }
  expect(read('ci/build-musl.sh')).toContain('\nexport VCPKG_FORCE_SYSTEM_BINARIES=1');
});

describe('whose caches a run restores', () => {
  interface Step {
    readonly id?: string;
    readonly name?: string;
    readonly if?: string;
    readonly uses?: string;
    readonly with?: { readonly key?: string; readonly 'restore-keys'?: string };
  }
  /** What the expressions a key begins with stand for, one value for each leg or target. */
  const legs = parseLegs(ci);
  const macos = parseMacosLegs(ci).map((m) => `macos-${m.name}`);
  const matrix: Record<string, readonly string[]> = {
    'matrix.name': legs.map((l) => l.name),
    'env.CCACHE_LEG': legs.map((l) => l.name),
    'env.CCACHE_KEY': legs.map((l) => `ccache-${l.name}`),
    'matrix.cc': [...new Set(legs.map((l) => l.cc))],
    'matrix.target': ['linux-x86_64', 'linux-aarch64'],
    'steps.tools.outputs.key': ['apt-'], // ci/apt-tools.sh --key
    'steps.keys.outputs.apt': ['apt-'],
  };

  /** Each key a workflow's cache steps save, and each they restore, up to its first unknown part. */
  function heads(text: string): {
    saved: Set<string>;
    restored: Set<string>;
    job: Map<string, Set<string>>;
  } {
    const [saved, restored] = [new Set<string>(), new Set<string>()];
    const job = new Map<string, Set<string>>();
    const { jobs } = Bun.YAML.parse(text) as { jobs: Record<string, { steps?: Step[] }> };
    for (const [id, { steps = [] }] of Object.entries(jobs)) {
      const known = { ...matrix };
      const own = /"?ccache=(ccache-(?:[a-z]+-|\$CCACHE_LEG-))/.exec(jobBody(text, id))?.[1];
      if (id === 'macos') known['env.CCACHE_LEG'] = macos;
      if (own !== undefined)
        known['steps.keys.outputs.ccache'] = own.includes('$')
          ? macos.map((leg) => own.replace('$CCACHE_LEG', leg))
          : [own];
      const headsOf = (template: string): string[] => {
        const m = /\$\{\{ (.*?) \}\}/.exec(template);
        if (m === null) return [template];
        const values = known[m[1] ?? ''];
        if (values === undefined) return [template.slice(0, m.index)];
        const put = (value: string): string =>
          template.slice(0, m.index) + value + template.slice(m.index + m[0].length);
        return values.flatMap((value) => headsOf(put(value)));
      };
      for (const s of steps)
        if (s.id !== undefined && s.with?.key !== undefined)
          known[`steps.${s.id}.outputs.cache-primary-key`] = headsOf(s.with.key);
      for (const s of steps) {
        if (!/^actions\/cache[/@]/.test(s.uses ?? '')) continue;
        const key = headsOf(s.with?.key ?? '');
        const before = (s.with?.['restore-keys'] ?? '').split('\n').filter((k) => k.trim() !== '');
        if (!/^actions\/cache\/restore@/.test(s.uses ?? '')) for (const k of key) saved.add(k);
        if (/^actions\/cache\/save@/.test(s.uses ?? '')) continue;
        const all = [...key, ...before.flatMap((k) => headsOf(k.trim()))];
        for (const k of all) restored.add(k);
        job.set(id, new Set([...(job.get(id) ?? []), ...all]));
      }
    }
    return { saved, restored, job };
  }
  const meets = (restored: Iterable<string>, saved: Iterable<string>): string[] =>
    [...restored].flatMap((r) =>
      [...saved].filter((s) => r.startsWith(s) || s.startsWith(r)).map((s) => `${r} takes ${s}`),
    );
  const [ours, theirs] = [heads(ci), heads(release)];

  // Failure first: what a merged pull request compiled runs in main's macOS job, which saved the clone
  // of vcpkg, its program included, under the name that a release restored it by.
  test('a release restores nothing that ci.yml or warm.yml saves', () => {
    expect([...ours.saved]).toContain('ccache-gcc-14-1-'); // and warm.yml's: the same keys (ci-warm.test.ts)
    expect([...ours.saved]).toContain('tidy-1-');
    expect([...theirs.restored].length).toBeGreaterThan(5);
    for (const head of [...ours.saved, ...theirs.restored]) expect(head).toMatch(/^[a-z]+-/);
    expect(meets(theirs.restored, ours.saved)).toEqual([]);
  });

  /** The entry GitHub gives a step: every key in the run's own scope first, then the same in main's;
   * of several that begin with one, the newest. */
  function given(
    s: Step | undefined,
    scopes: readonly (readonly string[])[],
    put: Readonly<Record<string, string>>,
  ): string | undefined {
    const fill = (text: string): string =>
      text.replaceAll(/\$\{\{ (.*?) \}\}/g, (_, name: string) => put[name] ?? `<${name}>`);
    const keys = [s?.with?.key ?? '', ...(s?.with?.['restore-keys'] ?? '').split('\n')]
      .map((k) => fill(k.trim()))
      .filter((k) => k !== '');
    for (const entries of scopes)
      for (const key of keys) {
        const hit = entries.find((e) => e.startsWith(key));
        if (hit !== undefined) return hit;
      }
    return undefined;
  }
  const steps = (job: string): Step[] =>
    (Bun.YAML.parse(ci) as { jobs: Record<string, { steps: Step[] }> }).jobs[job]?.steps ?? [];

  // Failure first: with "any cache of this compiler" last in one list, tsan took the ASan objects its
  // pull request had saved and not its own from main: 3 hits of 457, 679 s (53233220176).
  test("a leg takes main's ccache of its own before another leg's of the branch", () => {
    const saved = ['ccache-clang-19-1-dd-pr7-aa'];
    const mains = ['ccache-clang-19-1-dd-main-bb', 'ccache-tsan-dd-main-bb'];
    const put = {
      'env.CCACHE_LEG': 'tsan',
      'env.CCACHE_KEY': 'ccache-tsan-dd-pr7',
      'matrix.cc': 'clang-19',
      'steps.keys.outputs.deps': 'dd',
    };
    const [build, mac] = ['build', 'macos'].map(
      (job) => (name: string) => steps(job).find((s) => s.name === name),
    );
    expect(given(build?.('Restore ccache'), [saved, mains], put)).toBe('ccache-tsan-dd-main-bb');
    const other = build?.("Restore another leg's ccache");
    expect(given(other, [saved, []], put)).toBe('ccache-clang-19-1-dd-pr7-aa');
    const onMac = {
      ...put,
      'env.CCACHE_LEG': 'macos-2',
      'steps.keys.outputs.ccache': 'ccache-macos-2-dd-pr7',
    };
    const macs = ['ccache-macos-1-dd-main-bb', 'ccache-macos-2-dd-main-bb'];
    const first = mac?.('Restore ccache');
    expect(given(first, [['ccache-macos-1-dd-pr7-aa'], macs], onMac)).toBe(macs[1]);
    // The second step is for a leg that found neither.
    for (const s of [other, mac?.("Restore another machine's ccache")])
      expect(s?.if).toContain("steps.ccache-restore.outputs.cache-matched-key == ''");
  });

  // Failure first: a pull request's legs saved 2 GB a push and the run by hand beside it 2.7 more, of
  // GitHub's 10: main's went, and the builds of v1.19.0 and v1.20.0 found no cache at all.
  test('a branch keeps its objects as artifacts and saves no ccache', () => {
    for (const job of ['build', 'macos']) {
      const named = (name: string): Step | undefined => steps(job).find((s) => s.name === name);
      expect(named('Save ccache')?.if).toContain("env.KEEPS != 'true'");
      const keep = named('Keep the objects');
      expect(keep?.if).toMatch(/^always\(\) && env\.KEEPS == 'true'/);
      expect(keep?.with).toMatchObject({ 'if-no-files-found': 'ignore', overwrite: true });
      const take = named("Take this branch's objects");
      expect(take?.if).toContain('fromJSON(needs.changes.outputs.objects)[env.CCACHE_LEG]');
      expect(take).toMatchObject({ 'continue-on-error': true, with: { path: expect.any(String) } });
      expect(named('Restore ccache')?.if).toContain("steps.own.outcome != 'success'");
      expect(jobBody(ci, job)).toMatch(
        /KEEPS: \$\{\{ github\.ref != 'refs\/heads\/main' && \(github\.event_name != 'pull_request' \|\| github\.event\.pull_request\.head\.repo\.full_name == github\.repository\)/,
      );
      expect(jobBody(ci, job)).toMatch(/^ {6}actions: read\b/m);
    }
    expect(jobBody(ci, 'changes')).toContain(
      `LOL_HEAD_REPO: ${expr('github.event.pull_request.head.repo.full_name')}`,
    );
  });

  test('no Linux leg takes a clone of vcpkg made on macOS, whose program it cannot run', () => {
    const mac = [...(ours.job.get('macos') ?? []), ...(theirs.job.get('build-macos') ?? [])];
    const clones = mac.filter((k) => k.startsWith('vcpkg-clone-'));
    expect(clones.length).toBeGreaterThan(1);
    for (const id of ['build', 'fuzz']) expect(meets(ours.job.get(id) ?? [], clones)).toEqual([]);
  });
});

test('an e2e leg reads the ccache of the leg that builds as much, and never saves a part of it as the whole', () => {
  const build = jobBody(ci, 'build');
  // The last part of a compiler's tests is the one with the end-to-end suite (cmake/test_part.cmake).
  for (const last of ['gcc-14-2', 'clang-19-2'])
    expect(parseLegs(ci).find((l) => l.name === last)?.part).toBe('2/2');
  expect(build).toContain(
    `CCACHE_LEG: ${expr("matrix.name == 'gcc-14-e2e' && 'gcc-14-2' || matrix.name == 'clang-19-e2e' && 'clang-19-2' || matrix.name")}`,
  );
  expect(step(build, 'Restore ccache')).toContain(`ccache-${expr('env.CCACHE_LEG')}-`);
  expect(step(build, 'Save ccache')).toContain('env.CCACHE_LEG == matrix.name');
});

// Ubuntu 24.04's ccache takes days and seconds only: "1h" ended a fuzz job red that had found nothing.
test('every age given to ccache is in days or seconds', () => {
  const scripts = [ci, read('ci/build-musl.sh'), read('ci/build-macos.sh')].join('\n');
  const ages = [...scripts.matchAll(/--evict-older-than ("[^\n]*?s"|\S+)/g)].map((m) => m[1]);
  expect(ages.length).toBe(5); // the legs, macOS, the fuzz run and the two release builds
  for (const age of ages) expect(age).toMatch(/\d[ds]$|\)s"$/);
});

describe('ci/release-preflight.sh grades the tag before anything is built (CI15)', () => {
  const script = join(root, 'ci', 'release-preflight.sh');
  const repo = join(scratch, 'preflight');
  const env = {
    ...Object.fromEntries(
      Object.keys(process.env)
        .filter((name) => name.startsWith('GIT_'))
        .map((name) => [name, undefined]),
    ),
    GIT_CONFIG_GLOBAL: '/dev/null',
    GIT_AUTHOR_NAME: 't',
    GIT_AUTHOR_EMAIL: 't@example.com',
    GIT_COMMITTER_NAME: 't',
    GIT_COMMITTER_EMAIL: 't@example.com',
  };
  const git = async (...args: string[]): Promise<void> => {
    const r = await run(['git', ...args], { cwd: repo, env });
    if (r.code !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
  };

  /** A run as gh lists it: "<id> <status> <conclusion>", or none at all. */
  const runs = (text: string): string => {
    const [id, status, conclusion = ''] = text.split(' ');
    const other = { event: 'push', headBranch: 'main' };
    return JSON.stringify(text ? [{ databaseId: Number(id), status, conclusion, ...other }] : []);
  };

  /**
   * ci: main's ci.yml run of the commit; published: gh api's answer; musl: its release.yml run;
   * others: the releases there are, a draft with a "(draft)" behind it, null when gh fails;
   * whole: ci.yml's runs of every job, newest first, each "<id> <status> <conclusion> <tree>"
   * ("same" is the tag's own tree), null when gh fails; pulls: a pull request's, in the same words;
   * jobs: "<conclusion> <name>" of each job of a run, by its id, all of them green when not said;
   * onMain: what gh says of the PR's head against the tag's parent.
   * The fake gh answers as the real one does: the --json fields only, through the --jq filter.
   */
  async function preflight(
    tag: string,
    ci: string,
    published: 'no' | 'yes' | 'error',
    musl = '7 completed success',
    others: readonly string[] | null = ['v1.1.0', 'v0.9.0'],
    whole: readonly string[] | null = ['8 completed success same'],
    beside: {
      pulls?: readonly string[] | null;
      jobs?: Readonly<Record<string, readonly string[] | null>>;
      onMain?: string;
    } = {},
  ) {
    const rev = async (spec: string): Promise<string> =>
      (await run(['git', 'rev-parse', spec], { cwd: repo, env })).stdout.trim();
    const tree = await rev(`${tag}^{tree}`);
    const listed = (runs: readonly string[] | null | undefined) =>
      runs?.map((text) => {
        const [id, status, conclusion, of] = text.split(' ');
        const tree_id = of === 'same' ? tree : of;
        const head_sha = 'f'.repeat(40);
        return {
          ...{ id: Number(id), status, conclusion: conclusion || null, head_sha },
          head_commit: { tree_id },
        };
      });
    const nightly = listed(whole);
    const pulls = listed(beside.pulls === undefined ? [] : beside.pulls);
    const jobs = Object.entries({ '8': everyJob, ...beside.jobs }).map(([id, of]) => {
      const list = of?.map((j) => {
        const [conclusion = '', ...name] = j.split(' ');
        return { name: name.join(' '), conclusion };
      });
      const answer = `printf '%s' '${JSON.stringify({ jobs: list })}' | jq -r "$4"`;
      return `"api repos/o/r/actions/runs/${id}/jobs?per_page=100") ${list ? answer : 'exit 1'} ;;`;
    });
    const list = others?.map((o) => ({ tag_name: o.split(' ')[0], draft: o.endsWith('(draft)') }));
    const api = { no: 'echo "HTTP 404: Not Found" >&2; exit 1', yes: 'echo "{}"', error: 'exit 1' };
    const f = fakes({
      gh: `case "$1 $2" in
  "api repos/o/r/releases?per_page=100") ${list ? `printf '%s' '${JSON.stringify(list)}' | jq -r "$4"` : 'exit 1'} ;;
  "api repos/o/r/actions/workflows/ci.yml/runs?event=workflow_dispatch&per_page=50")
    ${nightly ? `printf '%s' '${JSON.stringify({ workflow_runs: nightly })}' | jq -r "$4"` : 'exit 1'} ;;
  "api repos/o/r/actions/workflows/ci.yml/runs?event=schedule&per_page=50")
    ${nightly ? `echo '{"workflow_runs":[]}' | jq -r "$4"` : 'exit 1'} ;;
  "api repos/o/r/actions/workflows/ci.yml/runs?event=pull_request&per_page=100")
    ${pulls ? `printf '%s' '${JSON.stringify({ workflow_runs: pulls })}' | jq -r "$4"` : 'exit 1'} ;;
  "api repos/o/r/compare/${await rev(`${tag}^{commit}^`)}...${'f'.repeat(40)}")
    echo '{"status":"${beside.onMain ?? 'ahead'}"}' | jq -r "$4" ;;
  ${jobs.join('\n  ')}
  "run list") case "$*" in *release.yml*) runs='${runs(musl)}' ;; *) runs='${runs(ci)}' ;; esac
    while [ $# -gt 0 ]; do
      case "$1" in --json) fields=$2 ;; --jq) filter=$2 ;; esac
      shift
    done
    printf '%s' "$runs" | jq -r "map({$fields}) | $filter" ;;
  api*) ${api[published]} ;;
esac`,
    });
    const r = await run(['sh', script, tag], {
      cwd: repo,
      env: { ...env, PATH: `${f.dir}:${process.env['PATH']}`, GITHUB_REPOSITORY: 'o/r' },
    });
    return { ...r, calls: f.calls() };
  }

  /** The jobs that the tag's ci.yml, as `setup` writes it, has on machines. */
  const everyJob = [
    ...['gcc-14-1', 'gcc-16-1', 'tidy-1', 'web-unit'].map((leg) => `success bin/check (${leg})`),
    ...['success macos (1)', 'success macos (slow)'],
  ];

  /** A tagged commit that breaks something, with what its version's file says of it. */
  async function breaking(version: string, text: string, ...message: string[]): Promise<void> {
    writeFileSync(
      join(repo, `docs/changelog/${version}.md`),
      `# ${version}\n\n2027-01-02\n\n${text}\n`,
    );
    await git('add', '.');
    await git('commit', '-q', ...message);
    await git('tag', '-a', `v${version}`, '-m', version);
  }

  test('setup', async () => {
    mkdirSync(join(repo, 'docs/changelog'), { recursive: true });
    mkdirSync(join(repo, '.github/workflows'), { recursive: true });
    writeFileSync(
      join(repo, '.github/workflows/ci.yml'),
      [
        'LEGS: |',
        '  - { name: gcc-14-1, cc: gcc-14, cxx: g++-14, args: "--only asan", part: 1/2 }',
        '  - { name: gcc-16-1, cc: gcc-16, cxx: g++-16, args: "--only asan", nightly: true }',
        '  - { name: tidy-1, cc: clang-19, cxx: clang++-19, args: "--only tidy", shard: 1/8 }',
        'WEB_LEGS: |',
        '  - { name: web-unit, part: "unit,job" }',
        'MACOS_LEGS: |',
        '  - { macos: 1, part: 1/2, args: "" }',
        '  - { macos: slow, part: unit, args: "-L slow", nightly: true }',
        '',
      ].join('\n'),
    );
    await git('init', '-q', '-b', 'main');
    await git('commit', '-q', '--allow-empty', '-m', 'zero');
    for (const version of ['1.2.0', '1.4.0'])
      writeFileSync(
        join(repo, `docs/changelog/${version}.md`),
        `# ${version}\n\n2027-01-02\n\nNews.\n`,
      );
    await git('add', '.');
    await git('commit', '-q', '-m', 'one');
    await git('tag', '-a', 'v1.2.0', '-m', 'v1.2.0');
    await git('tag', '-a', 'v1.5.0', '-m', 'v1.5.0'); // nobody wrote what it changes
    await git('tag', '-a', 'v1.4.0-rc.2', '-m', 'v1.4.0-rc.2');
    await breaking('1.6.0', 'News.', '-m', 'feat(cli)!: --old is gone');
    await breaking(
      '1.7.0',
      'News.\n\n**Breaking:** late.',
      '-m',
      'fix: a',
      '-m',
      'BREAKING CHANGE: b',
    );
    await breaking('1.8.0', '**Breaking:** `--old` is gone.', '-m', 'feat!: c');
    await breaking('1.9.0', 'News.', '-m', 'docs: how to title', '-m', 'Such as\nfeat!: drop x\n');
    await git('tag', 'v1.2.1'); // lightweight
    await git('tag', '-a', 'v1.2', '-m', 'bad version');
    await git('checkout', '-q', '-b', 'side');
    await git('commit', '-q', '--allow-empty', '-m', 'side');
    await git('tag', '-a', 'v1.3.0', '-m', 'v1.3.0');
    await git('checkout', '-q', 'main');
    await git('update-ref', 'refs/remotes/origin/main', 'main');
  });

  test('a green, annotated, unpublished tag on main passes', async () => {
    const r = await preflight('v1.2.0', '6 completed success', 'no');
    expect(r.stderr).toBe('');
    expect(r.code).toBe(0);
    expect(r.stdout).toContain('release-preflight: v1.2.0 ok');
  });

  test('each precondition stops the run with its reason', async () => {
    const cases: [string, string, 'no' | 'yes' | 'error', string][] = [
      ['v1.2', '6 completed success', 'no', 'not a version'],
      ['v1.2.1', '6 completed success', 'no', 'not an annotated tag'],
      ['v1.3.0', '6 completed success', 'no', 'is not on main'],
      ['v1.5.0', '6 completed success', 'no', 'has no docs/changelog/1.5.0.md: write what'],
      ['v1.2.0', '6 completed failure', 'no', "is 'failure'"],
      ['v1.2.0', '6 in_progress ', 'no', "is 'in_progress'"],
      ['v1.2.0', '', 'no', "is 'not run'"],
      ['v1.2.0', '6 completed success', 'yes', 'already published'],
      ['v1.2.0', '6 completed success', 'error', 'cannot tell whether'],
    ];
    for (const [tag, conclusion, published, reason] of cases) {
      const r = await preflight(tag, conclusion, published);
      expect({ tag, conclusion, published, code: r.code }).toEqual({
        tag,
        conclusion,
        published,
        code: 1,
      });
      expect(r.stderr).toContain(reason);
    }
  });

  test('a break since the last release has to open the notes', async () => {
    for (const [tag, subject] of [
      ['v1.6.0', 'feat(cli)!: --old is gone'],
      ['v1.7.0', 'fix: a'],
    ] as const) {
      const r = await preflight(tag, '6 completed success', 'no');
      expect({ tag, code: r.code }).toEqual({ tag, code: 1 });
      expect(r.stderr).toContain(`does not open with "**Breaking:** …"`);
      expect(r.stderr).toContain(subject);
    }
    // Opened with it, or no break: a line of a body that looks like such a subject.
    for (const tag of ['v1.8.0', 'v1.9.0'])
      expect({ tag, err: (await preflight(tag, '6 completed success', 'no')).stderr }).toEqual({
        tag,
        err: '',
      });
  });

  // Failure first: with v1.13.0-rc.1 out, v1.12.0 was published, then its `verify` updated to the rc.
  test('a version below a published one is refused: `lol update --pre` would take that one', async () => {
    const graded = async (tag: string, others: readonly string[] | null) =>
      preflight(tag, '6 completed success', 'no', undefined, others);
    for (const [tag, others] of [
      ['v1.2.0', []], // the first one
      ['v1.2.0', ['v1.2.0-rc.10', 'v1.1.9', 'v0.40.0', 'v3.0.0 (draft)']],
      ['v1.4.0-rc.2', ['v1.4.0-rc.1', 'v1.4.0-alpha.7', 'v1.3.0']],
    ] as const)
      expect({ tag, others, code: (await graded(tag, others)).code }).toEqual({
        tag,
        others,
        code: 0,
      });
    for (const [tag, newer] of [
      ['v1.2.0', 'v1.10.0'], // by number, not by letter
      ['v1.2.0', 'v1.2.1-rc.1'],
      ['v1.4.0-rc.2', 'v1.4.0-rc.10'],
      ['v1.4.0-rc.2', 'v1.4.0'],
    ] as const) {
      const r = await graded(tag, ['v1.1.0', newer, 'v0.9.0']);
      expect({ tag, newer, code: r.code }).toEqual({ tag, newer, code: 1 });
      expect(r.stderr).toContain(`${newer} is published and newer`);
    }
    const unknown = await graded('v1.2.0', null);
    expect(unknown.code).toBe(1);
    expect(unknown.stderr).toContain('cannot list the releases');
  });

  test("main's own release build of the commit comes first: its objects make the tag's build short", async () => {
    for (const musl of ['', '7 completed success', '7 completed cancelled'])
      expect({
        musl,
        code: (await preflight('v1.2.0', '6 completed success', 'no', musl)).code,
      }).toEqual({ musl, code: 0 });
    const running = await preflight('v1.2.0', '6 completed success', 'no', '7 in_progress ');
    expect(running.code).toBe(1);
    expect(running.stderr).toContain('gh run watch 7 --exit-status');
    const red = await preflight('v1.2.0', '6 completed success', 'no', '7 completed failure');
    expect(red.code).toBe(1);
    expect(red.stderr).toContain('is red: gh run view 7');
  });

  // Failure first: v1.18.0 was out 28 minutes before the run with the long tests and macOS's
  // end-to-end ones began, and that one ended red.
  test('a run of every job has passed on the same files, on main or on the branch before', async () => {
    // What makes a run by hand one of every job: it cannot be told to warm caches only. A run that
    // warm.yml calls is listed as one of warm.yml's.
    expect((Bun.YAML.parse(ci) as { on: Record<string, unknown> }).on['workflow_dispatch']).toBe(
      null,
    );
    const graded = async (whole: readonly string[] | null) =>
      preflight('v1.2.0', '6 completed success', 'no', undefined, undefined, whole);
    for (const whole of [
      ['8 completed success same'],
      ['9 in_progress  same', '8 completed success same'],
      ['9 completed failure other', '8 completed success same', '7 completed failure same'],
    ])
      expect({ whole, code: (await graded(whole)).code }).toEqual({ whole, code: 0 });
    for (const [whole, reason] of [
      [[], 'gh workflow run ci.yml --ref main'],
      [['9 completed success other'], 'gh workflow run ci.yml --ref main'],
      [['9 in_progress  same'], 'gh run watch 9 --exit-status'],
      [['9 completed failure same', '8 completed success same'], 'gh run view 9 --log-failed'],
      [null, 'cannot list'],
    ] as const) {
      const r = await graded(whole);
      expect({ whole, code: r.code }).toEqual({ whole, code: 1 });
      expect(r.stderr).toContain(reason);
    }
  });

  // A run by hand beside the pull request's leaves to that one what it grades (scripts/ci-scope.ts).
  test('what the whole run left out is green in the pull request run on the same files', async () => {
    const extras = [
      'success bin/check (gcc-16-1)',
      'success bin/check (tidy-1)',
      'success macos (slow)',
      `skipped bin/check (${expr('matrix.name')})`,
    ];
    const rest = [
      'success bin/check (gcc-14-1)',
      'success bin/check (web-unit)',
      'success macos (1)',
    ];
    const graded = async (beside: Parameters<typeof preflight>[6]) =>
      preflight('v1.2.0', '6 completed success', 'no', undefined, undefined, undefined, {
        ...{ pulls: ['5 completed success same'], onMain: 'ahead' },
        ...beside,
        jobs: { '8': extras, '5': rest, ...beside?.jobs },
      });
    expect((await graded({})).stderr).toBe('');
    expect((await graded({})).code).toBe(0);
    // Newer runs on other files say nothing of these.
    const others = ['7 completed failure other', '5 completed success same'];
    expect((await graded({ pulls: others })).code).toBe(0);
    const one = 'bin/check (gcc-14-1)';
    const refused: [Parameters<typeof preflight>[6], string][] = [
      [{ pulls: [] }, `${one}, bin/check (web-unit), macos (1)`],
      [{ pulls: [] }, 'gh workflow run ci.yml --ref main'],
      [{ pulls: null }, 'cannot list'],
      [{ pulls: ['5 completed success other'] }, 'no pull request run ended on them'],
      [{ pulls: ['5 in_progress  same'] }, 'no pull request run ended on them'],
      [{ pulls: ['5 completed cancelled same'] }, "is 'cancelled': gh run view 5"],
      [{ pulls: ['5 completed failure same'] }, "is 'failure': gh run view 5"],
      [{ pulls: ['9 completed cancelled same', '5 completed success same'] }, 'gh run view 9'],
      [{ onMain: 'diverged' }, 'graded a merge with other files'],
      [{ onMain: '' }, 'graded a merge with other files'],
      [{ jobs: { '5': rest.slice(1) } }, one],
      [{ jobs: { '5': [`skipped ${one}`, ...rest.slice(1)] } }, one],
      [{ jobs: { '5': [`cancelled ${one}`, ...rest.slice(1)] } }, one],
      [{ jobs: { '5': null } }, 'cannot list the jobs of 5'],
      [{ jobs: { '8': null } }, 'cannot list the jobs of 8'],
      // Red in the whole run: no green one of the pull request's covers that.
      [{ jobs: { '8': [...extras, `failure ${one}`] } }, 'is not all green'],
      [{ jobs: { '8': extras.slice(1) } }, 'bin/check (gcc-16-1)'],
    ];
    await Promise.all(
      refused.map(async ([beside, reason]) => {
        const r = await graded(beside);
        expect({ beside, code: r.code }).toEqual({ beside, code: 1 });
        expect(r.stderr).toContain(reason);
      }),
    );
  }, 30_000);

  /** The script of a step of release.yml, run as GitHub runs one without a `shell:`. */
  async function runStep(
    job: string,
    name: string,
    o: { cwd: string; env?: Record<string, string> },
  ) {
    const jobs = (Bun.YAML.parse(release) as Workflow).jobs;
    const script = jobs[job]?.steps.find((s) => s.name === name)?.run;
    if (script === undefined) throw new Error(`release.yml: no step "${name}" in ${job}`);
    expect(script).not.toContain(expr('').trim().slice(0, 3)); // no expression in a shell
    return run(['bash', '-e', '-c', script], { cwd: o.cwd, env: { ...env, ...o.env } });
  }
  interface Workflow {
    readonly jobs: Record<string, { steps: { name?: string; run?: string }[] }>;
  }

  /** A checkout in the signing job: the three builds, install.sh with the key's public half. */
  async function built() {
    const cwd = mkdtempSync(join(scratch, 'sign-'));
    const temp = join(cwd, 'temp');
    for (const dir of ['dist', 'temp', 'ci']) mkdirSync(join(cwd, dir));
    writeFileSync(join(cwd, 'ci/ssh-sign.sh'), read('ci/ssh-sign.sh'));
    for (const target of ['linux-x86_64', 'linux-aarch64', 'macos-aarch64'])
      for (const file of [
        `lol-${target}.gz`,
        `lol-${target}.tar.gz`,
        `THIRD-PARTY-NOTICES-${target}.txt`,
      ])
        writeFileSync(join(cwd, 'dist', file), file);
    const { publicKey, privateKey } = generateKeyPairSync('ed25519');
    const pem = publicKey.export({ type: 'spki', format: 'pem' }).toString().trim();
    const raw = publicKey.export({ type: 'spki', format: 'der' }).subarray(-32);
    const ssh = Buffer.concat([Buffer.from('\0\0\0\x0bssh-ed25519\0\0\0\x20', 'latin1'), raw]);
    writeFileSync(
      join(cwd, 'install.sh'),
      read('install.sh')
        .replace(/-----BEGIN PUBLIC KEY-----[\s\S]*?-----END PUBLIC KEY-----/, pem)
        .replace(/^ssh_pubkey='.*'$/m, `ssh_pubkey='ssh-ed25519 ${ssh.toString('base64')}'`),
    );
    const key = privateKey.export({ type: 'pkcs8', format: 'pem' }).toString().trim();
    const sign = (with_ = key) =>
      runStep('sign', 'Checksums + Ed25519 signatures', {
        cwd,
        env: { RUNNER_TEMP: temp, LOL_RELEASE_SIGNING_KEY: with_ },
      });
    return { cwd, temp, sign };
  }

  test('release.yml: signs all three builds and install.sh, with the key install.sh trusts', async () => {
    if (Bun.which('shred') === null) return; // the job runs on Linux
    const b = await built();
    const other = generateKeyPairSync('ed25519').privateKey;
    const wrong = await b.sign(other.export({ type: 'pkcs8', format: 'pem' }).toString());
    expect(wrong.code).not.toBe(0);
    expect(readdirSync(b.temp)).not.toContain('release-key.pem');
    const good = await b.sign();
    expect({ code: good.code, err: good.stderr }).toMatchObject({ code: 0 });
    expect(good.stdout).toContain('Good "lol-release" signature');
    expect(readdirSync(b.temp)).not.toContain('release-key.pem');
    const sums = readFileSync(join(b.cwd, 'dist/SHA256SUMS'), 'utf8');
    expect(sums.trim().split('\n')).toHaveLength(10);
    const ships = () =>
      runStep('publish', 'What was signed is what ships', { cwd: b.cwd }).then((r) => r.code);
    expect(await ships()).toBe(0);
    writeFileSync(join(b.cwd, 'dist/lol-linux-x86_64.tar.gz'), 'changed since');
    expect(await ships()).not.toBe(0);
  });

  test('release.yml: a build that is missing is not signed around', async () => {
    if (Bun.which('shred') === null) return;
    const b = await built();
    rmSync(join(b.cwd, 'dist/lol-macos-aarch64.gz'));
    expect((await b.sign()).code).not.toBe(0);
    expect(existsSync(join(b.cwd, 'dist/SHA256SUMS'))).toBe(false);
  });

  // Apache-2.0, MIT and BSD ask for it: their text goes wherever a binary with their code goes.
  test('release.yml: no build is packed without the licences of what is linked in', async () => {
    for (const [job, preset, target] of [
      ['build', 'dist-linux', expr('matrix.target')],
      ['build-macos', 'dist-macos', 'macos-aarch64'],
    ] as const) {
      const cwd = mkdtempSync(join(scratch, 'package-'));
      mkdirSync(join(cwd, 'build', preset), { recursive: true });
      const script = step(jobBody(release, job), 'Package').split('run: |\n')[1];
      const pack = () =>
        run(['bash', '-e', '-c', (script ?? '').replaceAll(target, 'this')], { cwd, env });
      for (const file of ['LICENSE', 'README.md', `build/${preset}/lol`])
        writeFileSync(join(cwd, file), file);
      expect({ job, code: (await pack()).code }).not.toEqual({ job, code: 0 });
      writeFileSync(join(cwd, `build/${preset}/THIRD-PARTY-NOTICES`), 'theirs');
      const packed = await pack();
      expect({ job, err: packed.stderr, code: packed.code }).toMatchObject({ code: 0 });
      const archive = await run(['tar', '-tzf', 'dist/lol-this.tar.gz'], { cwd });
      expect(archive.stdout).toContain('lol-this/THIRD-PARTY-NOTICES\n');
      expect(readdirSync(join(cwd, 'dist'))).toContain('THIRD-PARTY-NOTICES-this.txt');
    }
  });

  test('release.yml: nobody is given a release before it was verified, and a second try goes on', async () => {
    const cwd = mkdtempSync(join(scratch, 'publish-'));
    mkdirSync(join(cwd, 'dist'));
    mkdirSync(join(cwd, 'ci'));
    writeFileSync(join(cwd, 'dist/SHA256SUMS'), 'sums\n');
    writeFileSync(join(cwd, 'ci/release-notes.sh'), 'echo notes\n');
    const create = async (tag: string, published: string | null) => {
      const f = fakes({
        git: ':',
        gh: `case "$1 $2" in
  "api "*) ${published === null ? 'echo "HTTP 404" >&2; exit 1' : ':'} ;;
  "release download") printf '%s' '${published ?? ''}' ;;
esac`,
      });
      const r = await runStep('publish', 'Create the release', {
        cwd,
        env: {
          PATH: `${f.dir}:${process.env['PATH']}`,
          RUNNER_TEMP: cwd,
          GITHUB_REPOSITORY: 'o/r',
          GITHUB_REF_NAME: tag,
        },
      });
      return { code: r.code, creates: f.calls().filter((c) => c.startsWith('gh release create')) };
    };
    const first = await create('v1.2.0', null);
    expect(first.code).toBe(0);
    expect(first.creates).toHaveLength(1);
    expect(first.creates[0]).toEndWith('--verify-tag --latest=false');
    expect((await create('v1.2.0-rc.1', null)).creates[0]).toEndWith('--verify-tag --prerelease');
    // The job is run again after a later step of it failed.
    expect(await create('v1.2.0', 'sums\n')).toEqual({ code: 0, creates: [] });
    expect(await create('v1.2.0', 'other\n')).toMatchObject({ code: 1, creates: [] });

    const major = jobBody(release, 'major');
    expect(major).toContain('needs: [verify, verify-macos]');
    expect(major.indexOf('ci/release-major.sh')).toBeLessThan(major.indexOf('--latest'));
    expect(major).toContain(
      'gh release edit "$GITHUB_REF_NAME" --repo "$GITHUB_REPOSITORY" --latest',
    );
  });

  // The site shows a version once it has a tag (site/build.ts): the push that brought its file is too
  // early, and a release made with github.token starts no workflow by itself.
  test('release.yml rebuilds the site once the release is out, from a checkout with its tag', () => {
    type Step = { name?: string; run?: string; uses?: string; with?: Record<string, unknown> };
    type Jobs = { jobs: Record<string, { permissions?: Record<string, string>; steps: Step[] }> };
    const { publish } = (Bun.YAML.parse(release) as Jobs).jobs;
    const runs = publish?.steps.map((s) => s.run ?? '') ?? [];
    const created = runs.findIndex((s) => s.includes('gh release create "$GITHUB_REF_NAME"'));
    const rebuilt = runs.findIndex((s) => s.startsWith('gh workflow run pages.yml '));
    expect(created).toBeGreaterThan(-1);
    expect(rebuilt).toBeGreaterThan(created);
    expect(runs[rebuilt]).toEndWith('--ref main');
    expect(publish?.permissions).toMatchObject({ actions: 'write' }); // a dispatch needs it
    expect(step(jobBody(release, 'publish'), 'Rebuild the site (changelog)')).toContain(
      'continue-on-error: true',
    );

    const pages = read('.github/workflows/pages.yml');
    expect(pages).toMatch(/^ {2}workflow_dispatch:$/m);
    const { build } = (Bun.YAML.parse(pages) as Jobs).jobs;
    const checkout = build?.steps.find((s) => s.uses?.startsWith('actions/checkout@'));
    expect(checkout?.with).toMatchObject({ 'fetch-tags': true });
  });

  test('release.yml: every target is built, tried by the old lol and verified', () => {
    expect(jobBody(release, 'build-macos')).toContain('sh ci/build-macos.sh');
    for (const target of ['linux-x86_64', 'linux-aarch64', 'macos-aarch64'])
      expect(jobBody(release, 'old-update')).toContain(`{ target: ${target}, runner: `);
    expect(jobBody(release, 'publish')).toContain('needs: [old-update, bench]');
    expect(jobBody(release, 'verify-macos')).toContain('runner: [macos-15, macos-26]');
    // After a change of the key, the installer of now refuses what the old key signed.
    for (const job of ['verify', 'verify-macos']) {
      expect(jobBody(release, job)).toContain('fetch-depth: 0');
    }
    const linux = jobBody(release, 'verify');
    expect(linux).toContain('git show "$PREV:install.sh" > "$RUNNER_TEMP/previous.sh"');
    expect(linux).toContain('-v "$RUNNER_TEMP/previous.sh:/previous.sh:ro"');
    expect(linux.match(/LOL_VERSION="\$PREV" sh (\S+)/g)).toEqual([
      'LOL_VERSION="$PREV" sh /previous.sh',
    ]);
    const mac = read('ci/verify-macos.sh');
    expect(mac).toContain('git show "$PREV:install.sh" >"$work/previous.sh"');
    expect(mac.match(/^install "\$PREV" .*/gm)).toEqual([
      'install "$PREV" "$work/old" "$work/previous.sh"',
    ]);
  });

  // Failure first: two tags passed their preflights before either was out, and the `verify` of the
  // lower one updated to the higher one.
  test('release.yml: one tag at a time, from its preflight to the latest; nothing cancels one that runs', () => {
    const { concurrency } = Bun.YAML.parse(release) as { concurrency: Record<string, string> };
    expect(concurrency).toEqual({
      group: `release-${expr("startsWith(github.ref, 'refs/tags/') && 'tags' || github.ref")}`,
      'cancel-in-progress': expr("github.event_name == 'pull_request'"),
    });
  });

  test('release.yml: preflight is the first job of a tag; everything else waits on it', () => {
    const pre = jobBody(release, 'preflight');
    expect(pre).toContain("if: startsWith(github.ref, 'refs/tags/v')");
    expect(pre).toContain('run: sh ci/release-preflight.sh');
    expect(jobIds(release)[0]).toBe('preflight');
    const build = jobBody(release, 'build');
    expect(build).toContain('needs: preflight');
    expect(build).toContain("needs.preflight.result == 'success'");
    for (const job of jobIds(release).filter((j) => j !== 'preflight'))
      expect({ job, needs: /^ {4}needs: /m.test(jobBody(release, job)) }).toEqual({
        job,
        needs: true,
      });
  });
});

describe('memory budgets on a PR (CI14)', () => {
  test('release.yml grades the musl binary of a PR and of main, memory only', () => {
    const budgets = jobBody(release, 'budgets');
    // build's preflight is skipped on a PR and on main: the implicit success() would skip this too.
    expect(budgets).toContain(
      `if: ${expr("!cancelled() && needs.build.result == 'success' && !startsWith(github.ref, 'refs/tags/')")}`,
    );
    expect(budgets).toContain(
      '- run: bench/run.sh --budgets-only --memory --lol build/dist-linux/lol',
    );
    expect(budgets).toContain('needs: build');
  });
});

describe('caches (CI16)', () => {
  const filter = prune.split('--argjson branches "$branches" \'')[1]?.split("' <<<")[0] ?? '';

  async function pruned(
    caches: readonly object[],
    open: readonly number[],
    branches: readonly string[] = ['main'],
  ): Promise<number[]> {
    const file = join(scratch, `caches-${caches.length}.json`);
    writeFileSync(file, JSON.stringify(caches));
    const r = await run([
      'jq',
      '-r',
      '--argjson',
      'open',
      JSON.stringify(open.map((number) => ({ number }))),
      '--argjson',
      'branches',
      JSON.stringify(branches.map((name) => ({ name }))),
      filter,
      file,
    ]);
    if (r.code !== 0) throw new Error(r.stderr);
    return r.stdout
      .trim()
      .split('\n')
      .filter(Boolean)
      .map(Number)
      .sort((a, b) => a - b);
  }

  const sha = (c: string): string => c.repeat(40);
  const hash = (c: string): string => c.repeat(64);
  const at = (day: number): string => `2026-12-${String(day).padStart(2, '0')}T00:00:00Z`;
  const main = 'refs/heads/main';

  test('tags, closed PRs, and every lineage but its newest entry are pruned', async () => {
    const caches = [
      {
        id: 1,
        key: `ccache-musl-linux-x86_64-${sha('a')}`,
        ref: 'refs/tags/v1.0.0',
        createdAt: at(1),
      },
      // As GitHub's API really names it (gh cache list, 2026-12-21).
      { id: 2, key: `bun-${hash('b')}`, ref: 'refs/heads/refs/tags/v1.0.0', createdAt: at(1) },
      { id: 3, key: `vcpkg-clang-19-${hash('c')}`, ref: main, createdAt: at(1) },
      { id: 4, key: `vcpkg-clang-19-${hash('d')}`, ref: main, createdAt: at(2) },
      { id: 5, key: `vcpkg-gcc-14-cmake3.31.6-${hash('c')}`, ref: main, createdAt: at(1) },
      { id: 19, key: `vcpkg-gcc-14-cmake4.2.1-${hash('c')}`, ref: main, createdAt: at(2) },
      { id: 17, key: `bun-web-${hash('c')}`, ref: main, createdAt: at(1) },
      { id: 18, key: `bun-web-${hash('d')}`, ref: main, createdAt: at(2) },
      { id: 6, key: `vcpkg-musl-linux-x86_64-${hash('e')}`, ref: main, createdAt: at(1) },
      {
        id: 7,
        key: `vcpkg-musl-linux-x86_64-${hash('e')}-partial-9-1`,
        ref: main,
        createdAt: at(3),
      },
      { id: 8, key: `vcpkg-clone-${sha('1')}`, ref: main, createdAt: at(1) },
      { id: 9, key: `vcpkg-clone-${sha('2')}`, ref: main, createdAt: at(4) },
      { id: 10, key: `ccache-gcc-14-${hash('c')}-main-${sha('3')}`, ref: main, createdAt: at(1) },
      { id: 11, key: `ccache-gcc-14-${hash('c')}-main-${sha('4')}`, ref: main, createdAt: at(2) },
      { id: 12, key: `vcpkg-clang-19-${hash('c')}`, ref: 'refs/pull/5/merge', createdAt: at(1) },
      { id: 13, key: `vcpkg-clang-19-${hash('c')}`, ref: 'refs/pull/6/merge', createdAt: at(1) },
      { id: 14, key: `tidy-1-main-${sha('5')}`, ref: main, createdAt: at(1) },
      { id: 15, key: `tidy-1-main-${sha('6')}`, ref: main, createdAt: at(2) },
      { id: 16, key: `tidy-2-main-${sha('5')}`, ref: main, createdAt: at(1) },
    ];
    expect(await pruned(caches, [6])).toEqual([1, 2, 3, 5, 6, 8, 10, 12, 14, 17]);
  });

  test("of the fuzzers' inputs the newest entry of each machine stays", async () => {
    const key = (shard: number, c: string): string => `fuzz-corpus-${shard}-${sha(c)}50898140719`;
    const caches = [
      { id: 1, key: `${key(1, 'a')}1`, ref: main, createdAt: at(1) },
      { id: 2, key: `${key(1, 'a')}2`, ref: main, createdAt: at(2) },
      { id: 3, key: `${key(2, 'a')}1`, ref: main, createdAt: at(1) },
    ];
    expect(await pruned(caches, [])).toEqual([1]);
  });

  // Failure first: a release build's entries, half a gigabyte a push, waited for the next ci run.
  test('each workflow that saves a cache is followed by a sweep', () => {
    const { on } = Bun.YAML.parse(prune) as { on: { workflow_run: { workflows: string[] } } };
    const dir = join(root, '.github/workflows');
    const savers = readdirSync(dir)
      .map((f) => readFileSync(join(dir, f), 'utf8'))
      .filter((text) => /actions\/cache\/save@/.test(text))
      .map((text) => /^name: (.*)$/m.exec(text)?.[1] ?? '');
    expect(on.workflow_run.workflows.sort()).toEqual(savers.sort());
  });

  test('of the clang-tidy results the newest entry of each leg and branch stays', async () => {
    const key = (lineage: string, c: string, run: string): string => `${lineage}-${sha(c)}${run}`;
    const caches = [
      { id: 1, key: key('tidy-1-main', 'a', '508981407191'), ref: main, createdAt: at(1) },
      { id: 2, key: key('tidy-1-main', 'b', '509182013661'), ref: main, createdAt: at(2) },
      { id: 3, key: key('tidy-2-main', 'a', '508981407191'), ref: main, createdAt: at(1) },
      { id: 4, key: key('tidy-1-pr6', 'c', '1'), ref: 'refs/pull/6/merge', createdAt: at(1) },
      { id: 5, key: key('tidy-1-pr6', 'c', '2'), ref: 'refs/pull/6/merge', createdAt: at(2) },
    ];
    expect(await pruned(caches, [6])).toEqual([1, 4]);
  });

  test("a deleted branch's caches are pruned, a live one's and main's stay", async () => {
    const key = `ccache-gcc-14-${hash('c')}-x-${sha('a')}`;
    const caches = [
      { id: 1, key, ref: 'refs/heads/feat/gone', createdAt: at(1) },
      { id: 2, key: `apt-${hash('b')}`, ref: 'refs/heads/feat/gone', createdAt: at(1) },
      { id: 3, key, ref: 'refs/heads/feat/live', createdAt: at(1) },
      { id: 4, key, ref: main, createdAt: at(1) },
      { id: 5, key, ref: 'refs/pull/6/merge', createdAt: at(1) },
    ];
    expect(await pruned(caches, [6], ['main', 'feat/live'])).toEqual([1, 2]);
    // main's never go, also when the list of branches came back empty.
    expect(await pruned(caches, [6], [])).toEqual([1, 2, 3]);
  });

  test('a tag run saves no cache nothing else can restore', () => {
    const notOnTag = "!startsWith(github.ref, 'refs/tags/')";
    for (const name of ['Save vcpkg packages', 'Save ccache', 'Save vcpkg clone'])
      expect({ name, step: step(jobBody(release, 'build'), name).includes(notOnTag) }).toEqual({
        name,
        step: true,
      });
    expect(jobBody(release, 'old-update')).toContain('no-cache: true');
  });
});

describe('ci/fuzz.sh: the nightly fuzzes every target (QA9)', () => {
  const script = join(root, 'ci', 'fuzz.sh');

  /** A tree with fuzz targets `names`; the fake libFuzzer binary crashes for `crashes`. */
  async function fuzz(
    names: readonly string[],
    crashes: readonly string[],
    more: readonly string[] = [],
    env: Readonly<Record<string, string>> = {},
  ) {
    const tree = mkdtempSync(join(scratch, 'fuzz-tree-'));
    mkdirSync(join(tree, 'ci'));
    writeFileSync(join(tree, 'ci', 'fuzz.sh'), readFileSync(script));
    mkdirSync(join(tree, 'tests', 'fuzz', 'corpus'), { recursive: true });
    writeFileSync(join(tree, 'tests', 'fuzz', 'replay_main.cpp'), '');
    for (const n of names) {
      writeFileSync(join(tree, 'tests', 'fuzz', `${n}.cpp`), '');
      mkdirSync(join(tree, 'tests', 'fuzz', 'corpus', n));
    }
    const vcpkg = mkdtempSync(join(scratch, 'vcpkg-'));
    writeFileSync(join(vcpkg, 'vcpkg'), '');
    chmodSync(join(vcpkg, 'vcpkg'), 0o755);
    // The fake libFuzzer binary: logs its argv, and for a crashing target writes the input where
    // -artifact_prefix says and exits like libFuzzer on a crash.
    const target = join(tree, 'fake-target');
    writeFileSync(
      target,
      [
        '#!/bin/sh',
        'name=$(basename "$0" | sed "s/^lol_fuzz_//")',
        'echo "$name $*" >> "$CALLS"',
        'for last in "$@"; do :; done',
        // Minimizing: what the night found, in one file of its own.
        'case " $* " in *" -merge=1 "*) cat "$last"/* > "$3/least" 2>/dev/null; exit $((MERGE)) ;; esac',
        // One input alone: red while it says boom.
        'if [ -f "$last" ]; then ! grep -q boom "$last"; exit; fi',
        `case " ${crashes.join(' ')} " in *" $name "*)`,
        '  for a in "$@"; do case $a in -artifact_prefix=*) p=$(echo "$a" | sed "s/^-artifact_prefix=//") ;; esac; done',
        '  echo "==7== ERROR: libFuzzer: timeout after 25 seconds"; echo boom > "$p"timeout-1; exit 70 ;;',
        'esac',
        'echo found > "$4/input"',
        '',
      ].join('\n'),
    );
    chmodSync(target, 0o755);
    // cmake --build copies it to each lol_fuzz_<name> its --target list names.
    const f = fakes({
      cmake: `[ "$1" = --build ] || { mkdir -p build/fuzz; exit 0; } # configure makes the dir
dir=$2; shift 2
while [ $# -gt 0 ]; do [ "$1" = --target ] && { shift; for t in "$@"; do cp '${target}' "$dir/$t"; done; break; }; shift; done`,
      // Two machines' artifacts of a run, each in a directory of its name.
      gh: `[ "$1 $2 $3" = "run download 53" ] || exit 1
while [ $# -gt 0 ]; do [ "$1" = --dir ] && to=$2; shift; done
mkdir -p "$to/fuzz-crashes-1" "$to/fuzz-crashes-3"
echo "\${INPUT:-boom}" > "$to/fuzz-crashes-1/sse-timeout-1"; echo log > "$to/fuzz-crashes-1/sse.log"
echo fine > "$to/fuzz-crashes-3/sse_json-crash-2"`,
    });
    const calls = join(f.dir, 'target-calls');
    writeFileSync(calls, '');
    const r = await run(['bash', join(tree, 'ci', 'fuzz.sh'), '--seconds', '7', ...more], {
      cwd: tree,
      env: {
        ...{ PATH: `${f.dir}:${process.env['PATH']}`, VCPKG_ROOT: vcpkg, CALLS: calls },
        ...{ GITHUB_RUN_ID: undefined, ...env },
      },
    });
    const all = readFileSync(calls, 'utf8').trim().split('\n').filter(Boolean).sort();
    const ran = all.filter((l) => !l.includes(' -merge=1 '));
    return { ...r, ran, merged: all.length - ran.length, tree, cmake: f.calls() };
  }

  test('every target fuzzes its own corpus copy for the time asked; green when none crashed', async () => {
    const r = await fuzz(['sse', 'toml'], []);
    expect({ code: r.code, stderr: r.stderr }).toEqual({ code: 0, stderr: '' });
    expect(r.cmake[0]).toContain('-DLOL_FUZZ=ON');
    expect(r.cmake[1]).toBe('cmake --build build/fuzz --target lol_fuzz_sse lol_fuzz_toml');
    expect(r.ran).toEqual([
      'sse -max_total_time=7 -timeout=25 -artifact_prefix=build/fuzz/crashes/sse- build/fuzz/corpus/sse tests/fuzz/corpus/sse',
      'toml -max_total_time=7 -timeout=25 -artifact_prefix=build/fuzz/crashes/toml- build/fuzz/corpus/toml tests/fuzz/corpus/toml',
    ]);
  });

  // Failure first: a hang of 03:30 was reported at 04:00 (libFuzzer waits 20 minutes), its log was on
  // no artifact, and the only command that came with it fuzzed every target anew.
  test('a crash is red, names the target and the replay, keeps its input and log; the others still run', async () => {
    const r = await fuzz(['sse', 'toml', 'html'], ['toml']);
    expect(r.code).toBe(1);
    expect(r.ran).toHaveLength(3);
    const input = 'build/fuzz/crashes/toml-timeout-1';
    expect(r.stderr).toContain(
      `fuzz: toml crashed: ${input} · replay: build/fuzz/lol_fuzz_toml -timeout=25 ${input}\n`,
    );
    expect(r.stderr).toContain('\n==7== ERROR: libFuzzer: timeout after 25 seconds\n');
    expect(readFileSync(join(r.tree, input), 'utf8')).toBe('boom\n');
    expect(readFileSync(join(r.tree, 'build/fuzz/crashes/toml.log'), 'utf8')).toContain('timeout');
    const env = { GITHUB_RUN_ID: '53' };
    const inCi = await fuzz(['html', 'sse', 'toml'], ['toml'], ['--shard', '1/2'], env);
    expect(inCi.stderr).toContain(
      `fuzz: toml crashed: ${input} · artifact fuzz-crashes-1 · replay: ci/fuzz.sh --replay 53\n`,
    );
  });

  test('what a run found is kept small for the next; a crash, or a red merge, loses nothing', async () => {
    const r = await fuzz(['sse', 'toml'], ['toml']);
    expect(r.merged).toBe(1); // not the one that crashed
    const corpus = (tree: string, name: string): string[] =>
      readdirSync(join(tree, 'build/fuzz/corpus', name));
    expect(corpus(r.tree, 'sse')).toEqual(['least']);
    const red = await fuzz(['sse'], [], [], { MERGE: '1' });
    expect(red.code).toBe(0);
    expect(corpus(red.tree, 'sse')).toEqual(['input']);
    expect(readdirSync(join(red.tree, 'build/fuzz/corpus'))).toEqual(['sse']);
  });

  test("--replay: a run's inputs, each through its own target, with no fuzzing", async () => {
    const names = ['sse', 'sse_json', 'toml'];
    const red = await fuzz(names, [], ['--replay', '53']);
    const at = 'tmp/lol/fuzz/53';
    expect(red.cmake).toContain(`gh run download 53 --pattern fuzz-crashes-* --dir ${at}`);
    expect(red.cmake.at(-1)).toBe(
      'cmake --build build/fuzz --target lol_fuzz_sse lol_fuzz_sse_json',
    );
    expect(red.ran).toEqual([
      `sse -timeout=25 ${at}/fuzz-crashes-1/sse-timeout-1`,
      `sse_json -timeout=25 ${at}/fuzz-crashes-3/sse_json-crash-2`,
    ]);
    expect(red.code).toBe(1);
    expect(red.stderr).toContain(`fuzz: still red: ${at}/fuzz-crashes-1/sse-timeout-1\n`);
    expect(red.stderr).not.toContain('sse_json-crash-2\n');
    const mended = await fuzz(names, [], ['--replay', '53'], { INPUT: 'fine' });
    expect({ code: mended.code, out: mended.stdout.trim().split('\n').at(-1) }).toEqual({
      code: 0,
      out: 'fuzz: 2 inputs of run 53: every one passes now',
    });
    expect((await fuzz(names, [], ['--replay', '54'])).code).toBe(1);
    expect((await fuzz(names, [], ['--replay', 'x'])).code).toBe(64);
  });

  test("the nightly goes on from the inputs of the nights before, which are main's", () => {
    const job = jobBody(ci, 'fuzz');
    const corpus = 'path: build/fuzz/corpus';
    const [restore = '', save = ''] = job.split(/\n\s+- /).filter((s) => s.includes(corpus));
    expect(restore).toContain('actions/cache/restore@');
    expect(restore).toContain(`restore-keys: fuzz-corpus-${expr('matrix.shard')}-`);
    expect(job.indexOf(restore)).toBeLessThan(job.indexOf('- run: ci/fuzz.sh'));
    expect(save).toContain('actions/cache/save@');
    expect(save).toContain("always() && github.ref == 'refs/heads/main'");
    expect(save).toContain(
      `key: fuzz-corpus-${expr('matrix.shard')}-${expr('github.sha')}${expr('github.run_id')}${expr('github.run_attempt')}`,
    );
    // Nor does a branch's run by hand leave its objects in main's 10 GB.
    const objects = job
      .split(/\n\s+- /)
      .find((s) => s.includes('actions/cache/save@') && s.includes('path: ~/.cache/ccache'));
    expect(objects).toContain("matrix.shard == 1 && github.ref == 'refs/heads/main'");
  });

  test('the parts together fuzz every target once, each alone builds only its own', async () => {
    const names = ['a', 'b', 'c', 'd', 'e'];
    const ran: string[] = [];
    for (const part of ['1/3', '2/3', '3/3']) {
      const r = await fuzz(names, [], ['--shard', part]);
      expect({ part, code: r.code }).toEqual({ part, code: 0 });
      const mine = r.ran.map((l) => l.split(' ')[0] ?? '');
      expect(r.cmake[1]).toEndWith(`--target ${mine.map((n) => `lol_fuzz_${n}`).join(' ')}`);
      ran.push(...mine);
    }
    expect(ran.sort()).toEqual(names);
  });

  test('a part that is none, or has no target, is refused', async () => {
    for (const bad of ['0/3', '4/3', 'x', '1'])
      expect({ bad, code: (await fuzz(['a', 'b', 'c'], [], ['--shard', bad])).code }).toEqual({
        bad,
        code: 64,
      });
    const none = await fuzz(['a'], [], ['--shard', '1/2']);
    expect({ code: none.code, ran: none.ran }).toEqual({ code: 1, ran: [] });
  });

  test('ci.yml: on the nightly only, its crashes kept, and its verdict reaches the watch', () => {
    const job = jobBody(ci, 'fuzz');
    expect(job).toContain(
      "github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'",
    );
    expect(job).toContain('- run: ci/fuzz.sh --seconds 300 --shard "$SHARD"');
    expect(job).toContain(`SHARD: ${expr('matrix.shard')}/${expr('strategy.job-total')}`);
    expect(job).toMatch(/matrix: \{ shard: \[1, 2, 3, 4\] \}/); // 1 to job-total, each once
    expect(job).toContain('path: build/fuzz/crashes');
    expect(jobBody(ci, 'nightly')).toContain('needs: [check, fuzz]');
  });
});

describe('web-images.yml: production takes the newest sha- image by itself', () => {
  type Job = {
    if?: string;
    permissions?: Record<string, string>;
    steps: { if?: string; run?: string; uses?: string }[];
  };
  const { jobs, concurrency } = Bun.YAML.parse(images) as {
    jobs: Record<string, Job>;
    concurrency: Record<string, string>;
  };
  const noPr = "github.event_name != 'pull_request'";

  test('only a green push to main of this repository, or a run by hand on main, gets past scope', () => {
    const when = (jobs['scope']?.if ?? '').replace(/\s+/g, ' ');
    for (const part of [
      "github.event_name == 'workflow_dispatch' && github.ref == 'refs/heads/main'",
      "github.event.workflow_run.conclusion == 'success'",
      "github.event.workflow_run.event == 'push'",
      "github.event.workflow_run.head_branch == 'main'",
      'github.event.workflow_run.head_repository.full_name == github.repository',
    ])
      expect(when).toContain(part);
    for (const job of ['build', 'publish']) expect(jobBody(images, job)).toContain('scope');
  });

  test('a pull request logs in nowhere, pushes nothing and makes no tag', () => {
    expect(jobs['publish']?.if).toContain(noPr);
    const steps = ['scope', 'build'].flatMap((job) => jobs[job]?.steps ?? []);
    const writes = steps.filter((s) => /docker login|--push/.test(s.run ?? ''));
    expect(writes).toHaveLength(3);
    for (const s of writes) expect({ run: s.run, if: s.if }).toEqual({ run: s.run, if: noPr });
    expect(images.match(/web-images\.ts tag/g)).toHaveLength(1);
  });

  test('a run on main is never cut in the middle of a push, and no image is ever deleted', () => {
    expect(concurrency['cancel-in-progress']).toBe(expr("github.event_name == 'pull_request'"));
    const code = images.replace(/#.*$/gm, '') + read('scripts/web-images.ts');
    expect(code).not.toMatch(
      /SOURCE_DATE_EPOCH|rewrite-timestamp|imagetools rm|packages\/.*versions/,
    );
    expect(images.replace(/#.*$/gm, '')).not.toMatch(/delete|prune/i);
    expect(jobs['build']?.steps.some((s) => (s.uses ?? '').includes('cache@'))).toBe(false);
  });
});
