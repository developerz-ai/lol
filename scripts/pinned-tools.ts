// bun scripts/pinned-tools.ts: the gate's pinned linters, fetched where they are missing (bin/setup
// and CI's lint job run it). The pins and their why: scripts/lib/pinned-tools.ts.

import { onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { fetchTools, PINNED_TOOLS, toolsDir } from './lib/pinned-tools';

export const HELP = `Usage: bun scripts/pinned-tools.ts
Puts the linters bin/check grades with into \${LOL_TOOLS:-~/.cache/lol-tools}, each a pinned release
whose sha256 is checked: ${Object.entries(PINNED_TOOLS)
  .map(([name, { version }]) => `${name} ${version}`)
  .join(', ')}. One that is there already is not fetched again.

Exit codes: 0 all are there · 1 one could not be fetched, or is not the pinned archive · 64 bad
usage · 75 none is pinned for this platform`;

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (args.positional.length > 0) throw usage(HELP);
    const dir = toolsDir();
    await fetchTools(run, PINNED_TOOLS, dir);
    process.stdout.write(`pinned-tools: ${Object.keys(PINNED_TOOLS).join(', ')} in ${dir}\n`);
    return EXIT.ok;
  });
}
