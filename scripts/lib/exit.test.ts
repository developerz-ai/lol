import { afterAll, expect, test } from 'bun:test';
import {
  closeSync,
  existsSync,
  mkdtempSync,
  openSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const root = mkdtempSync(join(tmpdir(), 'lol-exit-'));
afterAll(() => rmSync(root, { recursive: true, force: true }));

/** A script whose body writes far more than a pipe holds, marks that it is done, and ends red. */
const script = join(root, 'loud.ts');
writeFileSync(
  script,
  `import { writeFileSync } from 'node:fs';
import { main, red } from '${join(import.meta.dir, 'exit.ts')}';
await main(async () => {
  for (let i = 0; i < 20000; i++) {
    process.stdout.write('out ' + 'x'.repeat(60) + '\\n');
    process.stderr.write('err ' + 'x'.repeat(60) + '\\n');
  }
  writeFileSync(process.argv[2] ?? '', '');
  throw red('the verdict');
});
`,
);

test('a slow reader still gets every line and the verdict before the script exits', async () => {
  // The reader starts only when the body is done, as a busy CI runner's does.
  const mark = join(root, 'done');
  const slow = '{ until [ -e "$2" ]; do :; done; cat; }';
  const child = Bun.spawn(
    [
      'bash',
      '-c',
      `{ bun "$1" "$2" 2>&3 | ${slow} | grep -c "^out"; exit "\${PIPESTATUS[0]}"; } 3> >(${slow} | grep -c "^err\\|^the verdict" >&2)`,
      'slow',
      script,
      mark,
    ],
    { stdout: 'pipe', stderr: 'pipe' },
  );
  const [out, err, code] = await Promise.all([
    new Response(child.stdout).text(),
    new Response(child.stderr).text(),
    child.exited,
  ]);
  expect({ out: out.trim(), err: err.trim(), code }).toEqual({
    out: '20000',
    err: '20001',
    code: 1,
  });
});

test('a reader that left does not keep the script or change its exit code', async () => {
  const mark = join(root, 'left');
  const child = Bun.spawn(
    ['bash', '-c', 'set -o pipefail; bun "$1" "$2" 2>&1 | head -n 1', 'left', script, mark],
    { stdout: 'pipe', stderr: 'pipe' },
  );
  expect(await new Response(child.stdout).text()).toMatch(/^(out|err) x+\n$/);
  expect(await child.exited).toBe(1);
});

test('Ctrl-C ends a script whose reader stopped reading: 130', async () => {
  const mark = join(root, 'stuck');
  const fifo = join(root, 'fifo');
  Bun.spawnSync(['mkfifo', fifo]);
  const unread = openSync(fifo, 'r+'); // open, so no EPIPE, and never read
  const child = Bun.spawn(['bun', script, mark], { stdout: unread, stderr: unread });
  try {
    while (!existsSync(mark)) await Bun.sleep(5);
    child.kill('SIGINT');
    expect(await Promise.race([child.exited, Bun.sleep(4000).then(() => 'stuck')])).toBe(130);
  } finally {
    child.kill('SIGKILL');
    closeSync(unread);
  }
});

test.each(['SIGINT', 'SIGTERM', 'SIGHUP'] as const)(
  '%s (Ctrl-C, a kill, a closed terminal) ends the command it runs, then cleans up: 130',
  async (signal) => {
    const [pid, clean] = [join(root, `pid-${signal}`), join(root, `clean-${signal}`)];
    const busy = join(root, 'busy.ts');
    writeFileSync(
      busy,
      `import { writeFileSync } from 'node:fs';
import { run } from '${join(import.meta.dir, 'exec.ts')}';
import { main } from '${join(import.meta.dir, 'exit.ts')}';
const [pid = '', clean = ''] = process.argv.slice(2);
await main(async () => {
  try {
    return (await run(['sh', '-c', 'echo $$ > "$0"; exec sleep 60', pid])).code;
  } finally {
    writeFileSync(clean, '');
  }
});
`,
    );
    const child = Bun.spawn(['bun', busy, pid, clean], { stderr: 'ignore' });
    while (!existsSync(pid) || readFileSync(pid, 'utf8') === '') await Bun.sleep(5);
    child.kill(signal);
    expect(await child.exited).toBe(130);
    expect(existsSync(clean)).toBe(true);
    expect(() => process.kill(Number(readFileSync(pid, 'utf8')), 0)).toThrow();
  },
);
