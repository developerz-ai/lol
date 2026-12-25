// A checkout for the tests that start a bin/ script as a user does: the real bin/ and scripts/ in a
// directory of their own, with a cmake, a ninja and a compiler that are fakes.

import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const REPO = join(import.meta.dir, '../..');

export interface Ended {
  readonly code: number;
  readonly out: string;
  readonly err: string;
}

export class Checkout implements Disposable {
  readonly root = mkdtempSync(join(tmpdir(), 'lol-checkout-'));
  /** First on the scripts' PATH. */
  readonly tools = join(this.root, 'tools');
  /** Where the scripts are started: not in the checkout. */
  readonly elsewhere = join(this.root, 'another-project');

  constructor() {
    for (const part of ['bin', 'scripts', 'package.json'])
      cpSync(join(REPO, part), join(this.root, part), { recursive: true });
    for (const dir of [this.tools, this.elsewhere, join(this.root, 'vcpkg')]) mkdirSync(dir);
    writeFileSync(join(this.root, 'vcpkg.json'), '{"name":"lol"}\n');
    writeFileSync(join(this.root, 'vcpkg/vcpkg'), '#!/bin/sh\n', { mode: 0o755 });
    this.tool('c++-fake', '');
    this.tool('ninja', '');
    // Configures by leaving the files a build dir is known by; builds a `lol` and a `lol_tests` that
    // say how they were started. With a file `slow` in the root it only starts to.
    this.tool(
      'cmake',
      `echo "cmake $*" >> '${this.root}/calls'
dir=build/debug$LOL_BUILD_SUFFIX
case "$*" in
--preset*) mkdir -p $dir; echo "CMAKE_CXX_COMPILER:STRING=${this.tools}/c++-fake" > $dir/CMakeCache.txt; : > $dir/build.ninja; exit ;;
esac
if [ -e '${this.root}/slow' ]; then echo $$ > '${this.root}/building'; exec sleep 60; fi
echo '[1/2] Building CXX object a.o'
for name in lol lol_tests; do
  printf '#!/bin/sh\\necho "%s:$*"; pwd; cat; grep SigIgn /proc/self/status 2>/dev/null; exit 7\\n' $name > $dir/$name
  chmod +x $dir/$name
done`,
    );
  }

  /** A program the scripts find before the box's own. */
  tool(name: string, body: string): void {
    writeFileSync(join(this.tools, name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  }

  /** What the fakes that keep a list were called with. */
  calls(): string[] {
    return readFileSync(join(this.root, 'calls'), 'utf8').trim().split('\n');
  }

  start(
    script: string,
    args: readonly string[],
    more: Readonly<Record<string, string | undefined>> = {},
  ) {
    return Bun.spawn([join(this.root, 'bin', script), ...args], {
      cwd: this.elsewhere,
      env: {
        ...process.env,
        PATH: `${this.tools}:${process.env['PATH']}`,
        VCPKG_ROOT: join(this.root, 'vcpkg'),
        CXX: join(this.tools, 'c++-fake'),
        CC: 'cc',
        LOL_SEAT: '',
        ULTIMATE_HEAVY_HOLD: 'a slot', // the box's queue is not the test's
        GITHUB_ACTIONS: undefined, // nor is a CI job around it, whose steps are told whole
        GITHUB_STEP_SUMMARY: undefined,
        ...more,
      },
      stdin: new TextEncoder().encode('typed\n'),
      stdout: 'pipe',
      stderr: 'pipe',
    });
  }

  async run(...args: Parameters<Checkout['start']>): Promise<Ended> {
    const child = this.start(...args);
    const [out, err] = [new Response(child.stdout).text(), new Response(child.stderr).text()];
    return { code: await child.exited, out: await out, err: await err };
  }

  [Symbol.dispose](): void {
    rmSync(this.root, { recursive: true, force: true });
  }
}
