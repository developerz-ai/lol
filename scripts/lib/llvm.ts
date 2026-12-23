// The LLVM tools the gate grades with, each pinned to the major CI installs, in this one place
// (.github/workflows/ci.yml; ci-parity.test.ts holds the two together). A newer clang-tidy flags
// code an older one passes, and clang-format's output moves between majors, so a local run with
// another version would be red where CI is green, or the reverse. Never a silent fallback: the wrong
// major is refused (75) with the install line.

import type { Runner } from './exec';
import { refuse } from './exit';

/** Clang and clang-format: what Ubuntu 24.04, CI's runner, has. */
export const LLVM_MAJOR = 19;

/** clang-tidy: 2.5 to 2.8 times as fast as 19 on lol's files, as it skips system headers. */
export const TIDY_MAJOR = 22;

export type LlvmTool = 'clang-format' | 'clang-tidy';

export const majorOf = (tool: LlvmTool): number =>
  tool === 'clang-tidy' ? TIDY_MAJOR : LLVM_MAJOR;

/** Ubuntu has no clang-tidy of that major: it comes from LLVM's own repository. */
export const installLine = (tool: LlvmTool): string =>
  `${tool === 'clang-tidy' ? `ci/llvm-apt.sh ${TIDY_MAJOR} && sudo apt-get update && ` : ''}sudo apt-get install -y ${tool}-${majorOf(tool)}`;

/** The major version a tool reports (`... version 19.1.1 ...`), or undefined. */
export const reportedMajor = (versionText: string): number | undefined => {
  const match = /version (\d+)\./.exec(versionText);
  return match === null ? undefined : Number(match[1]);
};

/**
 * The path of `<tool>-<its major>`, else of `<tool>` when it reports that major; otherwise refuse
 * (75) with the apt line.
 */
export async function llvmTool(
  runner: Runner,
  script: string,
  tool: LlvmTool,
  which: (name: string) => string | null = (name) => Bun.which(name),
): Promise<string> {
  const major = majorOf(tool);
  const pinned = which(`${tool}-${major}`);
  if (pinned !== null) return pinned;
  const plain = which(tool);
  if (plain !== null && reportedMajor((await runner([plain, '--version'])).stdout) === major)
    return plain;
  const found = plain === null ? 'none on PATH' : `${tool} on PATH is another major`;
  throw refuse(
    `${script}: ${tool} ${major} is what CI grades with (${found}): ${installLine(tool)}`,
  );
}
