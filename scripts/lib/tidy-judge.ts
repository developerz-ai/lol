// Clean or red, from what clang-tidy printed. Part of the key of every stored result (bin/tidy): a
// change here analyses every file again, so what does not decide a verdict lives elsewhere.

const FINDING = /^(\/[^:]+):[0-9]+:[0-9]+: (?:warning|error): /;
const TALLY =
  /^[0-9]+ (?:warnings?|errors?)(?: and [0-9]+ errors?)? generated|^Suppressed |^Use -header-filter/;

/**
 * Two verified analyzer false positives inside third-party headers are still reported when their
 * path passes through our code (such a note overrides HeaderFilterRegex), and the header can be
 * neither fixed nor NOLINTed from here, so exactly these are dropped with their notes:
 *   boost/asio/   core.CallAndMessage, core.NullDereference: the analyzer does not model C++20
 *                 coroutine promises, so every co_await sees an "uninitialized" frame pointer
 *   catch2/       optin.core.EnumCastOutOfRange: REQUIRE_FALSE ORs ResultDisposition flags
 * Any other finding, in any file, stays.
 */
export function filter(
  log: string,
  root: string,
): { log: string; errors: number; dropped: number } {
  const kept: string[] = [];
  let errors = 0;
  let dropped = 0;
  let drop = false;
  for (const line of log.split('\n')) {
    const path = FINDING.exec(line)?.[1];
    if (path !== undefined) {
      const ours = path.startsWith(`${root}/src/`) || path.startsWith(`${root}/tests/`);
      const asio =
        path.includes('/include/boost/asio/') &&
        /\[clang-analyzer-core\.(CallAndMessage|NullDereference)[\],]/.test(line);
      const catch2 =
        path.includes('/include/catch2/') &&
        /\[clang-analyzer-optin\.core\.EnumCastOutOfRange[\],]/.test(line);
      drop = !ours && (asio || catch2);
      if (drop) dropped += 1;
      else if (line.includes(': error: ')) errors += 1;
    } else if (TALLY.test(line)) drop = false;
    else if (line.startsWith('Error while processing ')) {
      drop = false;
      errors += 1;
    }
    if (!drop) kept.push(line);
  }
  return { log: kept.join('\n'), errors, dropped };
}

export interface Verdict {
  readonly clean: boolean;
  readonly log: string;
  readonly dropped: number;
}

/**
 * Clean only when clang-tidy ran to completion (exit 1 = findings) and every error it reported was
 * a dropped third-party finding. A crash, a signal or one kept error is red.
 */
export function judge(code: number, output: string, root: string): Verdict {
  if (code === 0) return { clean: true, log: output, dropped: 0 };
  const { log, errors, dropped } = filter(output, root);
  return { clean: code === 1 && errors === 0 && dropped > 0, log, dropped };
}
