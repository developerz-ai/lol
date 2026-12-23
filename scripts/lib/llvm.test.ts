import { expect, test } from 'bun:test';
import { mkdtempSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { LLVM_MAJOR, llvmTool, reportedMajor, TIDY_MAJOR } from './llvm';

const version = (major: number) =>
  fakeRunner(() => ({ stdout: `Ubuntu LLVM version ${major}.1.8\n` }));

test('another major on PATH is refused with the install line, never used', async () => {
  const which = (name: string) => (name === 'clang-tidy' ? '/usr/bin/clang-tidy' : null);
  const error = (await llvmTool(version(19).run, 'bin/check', 'clang-tidy', which).catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(error.code).toBe(75);
  expect(error.message).toContain(`ci/llvm-apt.sh ${TIDY_MAJOR} && `);
  expect(error.message).toContain(`sudo apt-get install -y clang-tidy-${TIDY_MAJOR}`);
  const none = (await llvmTool(version(19).run, 'bin/check', 'clang-format', () => null).catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(none.code).toBe(75);
});

test('bin/tidy refuses another major, and runs the pinned one it finds', async () => {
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
      const path = Bun.which(tool);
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
  expect(await llvmTool(version(22).run, 'bin/check', 'clang-tidy', pinned)).toBe(
    '/usr/bin/clang-tidy-22',
  );
  const plain = (name: string) => (name === 'clang-format' ? '/usr/bin/clang-format' : null);
  expect(await llvmTool(version(LLVM_MAJOR).run, 'bin/check', 'clang-format', plain)).toBe(
    '/usr/bin/clang-format',
  );
});

test('reportedMajor', () => {
  expect(reportedMajor('Ubuntu clang-format version 19.1.1 (1ubuntu1)')).toBe(19);
  expect(reportedMajor('nothing')).toBeUndefined();
});
