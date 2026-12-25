// bin/dev [args]: builds lol (debug) and becomes it.

import { become, buildDebug } from './lib/debug';
import { EXIT, main } from './lib/exit';

export const HELP = `Usage: bin/dev [lol args...]     e.g. bin/dev -v (bin/dev -h is this help; bin/dev -- -h is lol's)

Builds lol alone (debug, ccache, mold when installed), then runs it with these arguments in the
directory you are in: try a change on another project from there. A build that goes well says
nothing (in a terminal: how far it is); a red one prints its errors.
Full logs in tmp/lol/dev/last/. LOL_SEAT=<name> builds in build/debug@<name> (bin/test -h).

Exit codes: lol's · 1 the build is red · 64 a bad LOL_SEAT · 75 a precondition is missing (cmake, ninja, vcpkg, a C++23 compiler)`;

if (import.meta.main) {
  await main(async () => {
    const [first, ...rest] = process.argv.slice(2);
    if (first === '-h' || first === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const args = first === undefined || first === '--' ? rest : [first, ...rest];
    return become(await buildDebug('bin/dev', 'lol'), args);
  });
}
