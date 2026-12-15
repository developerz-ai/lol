import { expect, test } from 'bun:test';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { LLVM_MAJOR, llvmTool, reportedMajor } from './llvm';

const version = (major: number) =>
  fakeRunner(() => ({ stdout: `Ubuntu LLVM version ${major}.1.8\n` }));

test('another major on PATH is refused with the install line, never used', async () => {
  const which = (name: string) => (name === 'clang-tidy' ? '/usr/bin/clang-tidy' : null);
  const error = (await llvmTool(version(22).run, 'bin/check', 'clang-tidy', which).catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(error.code).toBe(75);
  expect(error.message).toContain(`sudo apt-get install -y clang-tidy-${LLVM_MAJOR}`);
  const none = (await llvmTool(version(19).run, 'bin/check', 'clang-format', () => null).catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(none.code).toBe(75);
});

test('the pinned name first, else a plain one that reports the pinned major', async () => {
  const pinned = (name: string) =>
    name === `clang-tidy-${LLVM_MAJOR}` ? '/usr/bin/clang-tidy-19' : '/usr/bin/clang-tidy';
  expect(await llvmTool(version(22).run, 'bin/check', 'clang-tidy', pinned)).toBe(
    '/usr/bin/clang-tidy-19',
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
