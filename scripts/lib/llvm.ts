// The LLVM tools the gate grades with, pinned to CI's major version in this one place
// (.github/workflows/ci.yml installs clang-format-19 and clang-tidy-19; ci-parity.test.ts holds the
// two together). A newer clang-tidy flags code 19 passes, and clang-format's output moves between
// majors, so a local run with another version would be red where CI is green, or the reverse.
// Never a silent fallback: the wrong major is refused (75) with the install line.

import { mkdirSync, rmSync, symlinkSync } from 'node:fs';
import { join } from 'node:path';
import type { Runner } from './exec';
import { refuse } from './exit';

export const LLVM_MAJOR = 19;

/** The major version a tool reports (`... version 19.1.1 ...`), or undefined. */
export const reportedMajor = (versionText: string): number | undefined => {
  const match = /version (\d+)\./.exec(versionText);
  return match === null ? undefined : Number(match[1]);
};

/**
 * The path of `<tool>-19`, else of `<tool>` when it reports major 19; otherwise refuse (75) with
 * the apt line.
 */
export async function llvmTool(
  run: Runner,
  script: string,
  tool: 'clang-format' | 'clang-tidy',
  which: (name: string) => string | null = (name) => Bun.which(name),
): Promise<string> {
  const pinned = which(`${tool}-${LLVM_MAJOR}`);
  if (pinned !== null) return pinned;
  const plain = which(tool);
  if (plain !== null && reportedMajor((await run([plain, '--version'])).stdout) === LLVM_MAJOR)
    return plain;
  const found = plain === null ? 'none on PATH' : `${tool} on PATH is another major`;
  throw refuse(
    `${script}: ${tool} ${LLVM_MAJOR} is what CI grades with (${found}): sudo apt-get install -y ${tool}-${LLVM_MAJOR}`,
  );
}

/**
 * A directory whose `clang-tidy` is the pinned one, to put first on PATH for bin/tidy (which runs
 * `clang-tidy`). Recreated per run under the script's log dir.
 */
export function shimDir(logs: string, clangTidy: string): string {
  const dir = join(logs, `llvm-${LLVM_MAJOR}`);
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });
  symlinkSync(clangTidy, join(dir, 'clang-tidy'));
  return dir;
}
