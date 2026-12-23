// The clang-tidy the gate grades with, pinned to the major CI installs, in this one place
// (.github/workflows/ci.yml; ci-parity.test.ts holds the two together). A newer one flags code an
// older one passes, so a local run with another version would be red where CI is green, or the
// reverse. Never a silent fallback: the wrong major is refused (75) with the install line.
// clang-format is one program and pinned whole: scripts/lib/pinned-tools.ts.

import type { Runner } from './exec';
import { refuse } from './exit';
import type { Which } from './pinned-tools';

/** CI's Clang: what Ubuntu 24.04, its runner, has. */
export const LLVM_MAJOR = 19;

/** clang-tidy: 2.5 to 2.8 times as fast as 19 on lol's files, as it skips system headers. */
export const TIDY_MAJOR = 22;

/** Ubuntu has no clang-tidy of that major: it comes from LLVM's own repository. */
export const TIDY_INSTALL = `ci/llvm-apt.sh ${TIDY_MAJOR} && sudo apt-get update && sudo apt-get install -y clang-tidy-${TIDY_MAJOR}`;

/** The major version a tool reports (`... version 19.1.1 ...`), or undefined. */
export const reportedMajor = (versionText: string): number | undefined => {
  const match = /version (\d+)\./.exec(versionText);
  return match === null ? undefined : Number(match[1]);
};

/**
 * The path of `clang-tidy-<its major>`, else of a `clang-tidy` that reports that major; otherwise
 * refuse (75) with the install line.
 */
export async function clangTidy(
  runner: Runner,
  script: string,
  which: Which = Bun.which,
): Promise<string> {
  const pinned = which(`clang-tidy-${TIDY_MAJOR}`);
  if (pinned !== null) return pinned;
  const plain = which('clang-tidy');
  if (plain !== null && reportedMajor((await runner([plain, '--version'])).stdout) === TIDY_MAJOR)
    return plain;
  const found = plain === null ? 'none on PATH' : 'another major on PATH';
  throw refuse(
    `${script}: clang-tidy ${TIDY_MAJOR} is what CI grades with (${found}): ${TIDY_INSTALL}`,
  );
}
