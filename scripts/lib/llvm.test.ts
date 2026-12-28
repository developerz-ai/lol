import { expect, test } from 'bun:test';
import { mkdtempSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { clangTidy, LLVM_MAJOR, reportedMajor, TIDY_MAJOR } from './llvm';

const version = (major: number) =>
  fakeRunner(() => ({ stdout: `Ubuntu LLVM version ${major}.1.8\n` }));

test('another major on PATH is refused with the install line, never used', async () => {
  const which = (name: string) => (name === 'clang-tidy' ? '/usr/bin/clang-tidy' : null);
  const error = (await clangTidy(version(19).run, 'bin/check', which, 'linux').catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(error.code).toBe(75);
  expect(error.message).toContain(`ci/llvm-apt.sh ${TIDY_MAJOR} && `);
  expect(error.message).toContain(`sudo apt-get install -y clang-tidy-${TIDY_MAJOR}`);
  const none = (await clangTidy(version(19).run, 'bin/check', () => null, 'linux').catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(none.code).toBe(75);
});

// Not on a Mac, where Homebrew's answers whatever PATH says.
const onLinux = test.skipIf(process.platform === 'darwin');
onLinux('bin/tidy refuses another major, and runs the pinned one it finds', async () => {
  const bin = mkdtempSync(join(tmpdir(), 'lol-llvm-'));
  try {
    // A PATH of its own: the machine's own clang-tidy must not answer for the missing one.
    for (const tool of [
      'awk',
      'bash',
      'bun',
      'cat',
      'dirname',
      'env',
      'git',
      'mkdir',
      'mktemp',
      'rm',
      'tail',
    ]) {
      // The Bun that runs this: the one on PATH may be a version manager's shim, which needs more.
      const path = tool === 'bun' ? process.execPath : Bun.which(tool);
      if (path !== null) symlinkSync(path, join(bin, tool));
    }
    const fake = (name: string, major: number): void =>
      writeFileSync(
        join(bin, name),
        `#!/usr/bin/env bash\necho "LLVM version ${major}.1.0"\necho "ran ${name}" >>"${bin}/ran"\n`,
        { mode: 0o755 },
      );
    const root = join(import.meta.dir, '../..');
    const tidy = () => run(['bin/tidy', '--self-test'], { cwd: root, env: { PATH: bin } });

    fake('clang-tidy', LLVM_MAJOR);
    const refused = await tidy();
    expect(refused.code).toBe(75);
    expect(refused.stderr).toContain(`bin/tidy: clang-tidy ${TIDY_MAJOR} is what CI grades with`);

    rmSync(join(bin, 'ran'));
    fake(`clang-tidy-${TIDY_MAJOR}`, TIDY_MAJOR);
    await tidy(); // the fake finds nothing, so the self-test is red: only who ran matters here
    expect(await Bun.file(join(bin, 'ran')).text()).toBe(`ran clang-tidy-${TIDY_MAJOR}\n`);
  } finally {
    rmSync(bin, { recursive: true, force: true });
  }
});

test('the pinned name first, else a plain one that reports the pinned major', async () => {
  const pinned = (name: string) =>
    name === `clang-tidy-${TIDY_MAJOR}` ? '/usr/bin/clang-tidy-22' : '/usr/bin/clang-tidy';
  expect(await clangTidy(version(19).run, 'bin/check', pinned)).toBe('/usr/bin/clang-tidy-22');
  const plain = (name: string) => (name === 'clang-tidy' ? '/usr/bin/clang-tidy' : null);
  expect(await clangTidy(version(TIDY_MAJOR).run, 'bin/check', plain)).toBe('/usr/bin/clang-tidy');
});

test("on a Mac Homebrew's, which is not on PATH, and its install line", async () => {
  const brewed = '/opt/homebrew/opt/llvm@22/bin/clang-tidy';
  const which = (name: string) => (name === brewed ? name : null);
  const ours = version(TIDY_MAJOR).run;
  expect(await clangTidy(ours, 'bin/check', which, 'darwin')).toBe(brewed);
  for (const [found, platform, install] of [
    [() => null, 'darwin', 'brew install llvm@22'],
    [which, 'linux', 'ci/llvm-apt.sh'],
  ] as const) {
    const error = (await clangTidy(ours, 'bin/check', found, platform).catch(
      (e: unknown) => e,
    )) as ScriptExit;
    expect(error.code).toBe(75);
    expect(error.message).toContain(install);
  }
});

test('reportedMajor', () => {
  expect(reportedMajor('Ubuntu clang-format version 19.1.1 (1ubuntu1)')).toBe(19);
  expect(reportedMajor('nothing')).toBeUndefined();
});
