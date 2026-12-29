// bun scripts/deps.ts: the module dependency rule (docs/idea/12-architecture.md § Modules) over
// every include under src/lol/, and no structured binding of a co_await (lib/awaited.ts). Run by bin/check's scripts stage, and by the scoped gate when a
// file under src/lol/ changed.

import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { boundAwaits } from './lib/awaited';
import { violations } from './lib/deps';
import { run } from './lib/exec';
import { EXIT, main, red } from './lib/exit';
import { Git } from './lib/git';

export const HELP = `Usage: bun scripts/deps.ts
Checks every #include between modules under src/lol/ against the dependency rule
(docs/idea/12-architecture.md, as a table in scripts/lib/deps.ts). Prints one line per include the
rule does not allow, and one per structured binding of a co_await, which GCC 15 miscompiles.

Exit codes: 0 the sources follow both rules · 1 one or more do not`;

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const sources = await new Git(run, join(import.meta.dir, '..')).sources();
    const found = [...violations(sources), ...boundAwaits(sources)];
    if (found.length > 0)
      throw red(`${found.join('\n')}\ndeps: ${found.length} place(s) break a rule`);
    process.stdout.write('deps: every include follows the rule\n');
    return EXIT.ok;
  });
}
