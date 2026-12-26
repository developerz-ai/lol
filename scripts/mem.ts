// bin/mem valgrind|heaptrack: a memory tool over the debug build of the unit tests, or of lol.

import { mkdirSync, readdirSync } from 'node:fs';
import { basename, join, relative } from 'node:path';
import { become, buildDebug } from './lib/debug';
import { run } from './lib/exec';
import { EXIT, main, red, shutdown, usage } from './lib/exit';
import { needTools } from './lib/toolchain';

export const HELP = `Usage: bin/mem valgrind  [catch2 test spec]   memcheck: errors and definite leaks fail the run
       bin/mem heaptrack [catch2 test spec]   heap profile; prints the summary and the data file
       bin/mem <tool> --lol [lol args]        run lol instead of the tests

Sanitizer builds already catch most of this (bin/check); these give a second, uninstrumented
opinion and allocation profiles. Data files go to tmp/lol/. LOL_SEAT=<name> builds in
build/debug@<name>.

Exit codes: 0 clean · 64 bad usage · 75 the tool, vcpkg or a compiler is missing · other: errors found or the build failed`;

const SCRIPT = 'bin/mem';

const MEMCHECK = [
  '--tool=memcheck',
  '--error-exitcode=99',
  '--leak-check=full',
  '--errors-for-leak-kinds=definite',
  '--track-origins=yes',
  '--quiet',
] as const;

/** heaptrack over `program`, on this terminal; then the totals of its profile. */
async function heaptrack(program: string, args: readonly string[]): Promise<number> {
  const dir = join(import.meta.dir, '../tmp/lol');
  mkdirSync(dir, { recursive: true });
  const name = `heaptrack.${basename(program)}.${process.pid}`;
  const profiled = Bun.spawn(['heaptrack', '-o', join(dir, name), program, ...args], {
    stdio: ['inherit', 'inherit', 'inherit'],
    signal: shutdown.signal,
  });
  const code = await profiled.exited;
  // heaptrack adds the compression's suffix.
  const data = readdirSync(dir).find((f) => f.startsWith(`${name}.`));
  if (data === undefined) throw red(`${SCRIPT}: heaptrack wrote no profile (exit ${code})`);
  const path = relative(process.cwd(), join(dir, data));
  const printed = await run(['heaptrack_print', path]);
  const totals = /^total runtime[\s\S]*?^temporary memory allocations.*$/m.exec(
    printed.stdout,
  )?.[0];
  if (totals !== undefined) process.stdout.write(`${totals}\n`);
  process.stderr.write(`${SCRIPT}: profile in ${path}; open with heaptrack_gui\n`);
  if (code === 0 && printed.code !== 0)
    throw red(`${SCRIPT}: heaptrack_print cannot read it: ${printed.stderr.trim()}`);
  return code;
}

if (import.meta.main) {
  await main(async () => {
    const [tool, ...rest] = process.argv.slice(2);
    if (tool === '-h' || tool === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (tool !== 'valgrind' && tool !== 'heaptrack')
      throw usage(`usage: ${SCRIPT} valgrind|heaptrack [--lol] [args] (see -h)`);
    needTools(SCRIPT, [tool]);
    const lol = rest[0] === '--lol';
    const program = await buildDebug(SCRIPT, lol ? 'lol' : 'lol_tests');
    const args = lol ? rest.slice(1) : rest;
    if (tool === 'heaptrack') return heaptrack(program, args);
    return become(Bun.which(tool) ?? tool, [...MEMCHECK, program, ...args]);
  });
}
