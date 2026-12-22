import { afterAll, expect, test } from 'bun:test';
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { holderOf, tryLock } from './lock';

const root = mkdtempSync(join(tmpdir(), 'lol-lock-'));
afterAll(() => rmSync(root, { recursive: true, force: true }));

test('a held lock refuses a second holder and says who holds it; disposing frees it', () => {
  const path = join(root, 'deep', 'a.lock');
  const first = tryLock(path, 'one');
  expect(first).toBeDefined();
  expect(tryLock(path, 'two')).toBeUndefined();
  expect(holderOf(path)).toBe('one');
  first?.[Symbol.dispose]();
  const second = tryLock(path, 'two');
  expect(second).toBeDefined();
  // A disposer run twice must not close a descriptor someone else got since.
  first?.[Symbol.dispose]();
  expect(tryLock(path)).toBeUndefined();
  expect(holderOf(path)).toBe('two');
  second?.[Symbol.dispose]();
});

test('a file whose directory goes before it is open is not locked, and is no error', () => {
  // A link to nowhere: the directory is there for mkdir, and gone for open, every time.
  const path = join(root, 'raced.lock');
  symlinkSync(join(root, 'gone', 'a.lock'), path);
  expect(tryLock(path)).toBeUndefined();
  // Any other error still says so.
  expect(() => tryLock(join(root, 'x'.repeat(300)))).toThrow('ENAMETOOLONG');
});

test('a directory locks too; one that is gone is not lockable', () => {
  const dir = join(root, 'run');
  mkdirSync(dir);
  const held = tryLock(dir);
  expect(held).toBeDefined();
  expect(tryLock(dir)).toBeUndefined();
  held?.[Symbol.dispose]();
  expect(holderOf(join(root, 'nothing'))).toBe('');
});

test('the kernel frees the lock of a process killed with SIGKILL', async () => {
  const path = join(root, 'killed.lock');
  const script = join(root, 'hold.ts');
  writeFileSync(
    script,
    `import { tryLock } from '${join(import.meta.dir, 'lock.ts')}';
const held = tryLock(process.argv[2] ?? '', 'child');
console.log(held === undefined ? 'busy' : 'held');
await Bun.sleep(60_000);
held?.[Symbol.dispose]();
`,
  );
  const child = Bun.spawn(['bun', script, path], { stdout: 'pipe' });
  const reader = child.stdout.getReader();
  expect(new TextDecoder().decode((await reader.read()).value)).toBe('held\n');
  expect(tryLock(path)).toBeUndefined();
  child.kill('SIGKILL');
  await child.exited;
  const mine = tryLock(path);
  expect(mine).toBeDefined();
  mine?.[Symbol.dispose]();
});

test('a build a killed run left behind keeps the lock until it ends', async () => {
  const path = join(root, 'orphan.lock');
  const pidFile = join(root, 'orphan.pid');
  const script = join(root, 'build.ts');
  // What bin/test does: takes the lock, then runs its build step holding it too.
  writeFileSync(
    script,
    `import { run } from '${join(import.meta.dir, 'exec.ts')}';
import { tryLock } from '${join(import.meta.dir, 'lock.ts')}';
const held = tryLock(process.argv[2] ?? '');
await run(['sh', '-c', 'echo $$ > "$0.tmp" && mv "$0.tmp" "$0"; exec sleep 60', process.argv[3] ?? ''], {
  fds: held === undefined ? [] : [held.fd],
});
`,
  );
  const child = Bun.spawn(['bun', script, path, pidFile]);
  while (!existsSync(pidFile)) await Bun.sleep(5);
  const orphan = Number(readFileSync(pidFile, 'utf8'));
  try {
    child.kill('SIGKILL');
    await child.exited;
    expect(tryLock(path)).toBeUndefined();
  } finally {
    process.kill(orphan, 'SIGKILL');
  }
  let mine = tryLock(path);
  while (mine === undefined) {
    await Bun.sleep(5);
    mine = tryLock(path);
  }
  mine[Symbol.dispose]();
});

test('giving the lock back frees it even while a process it was passed to lives on', async () => {
  const path = join(root, 'passed.lock');
  const held = tryLock(path);
  const child = Bun.spawn(['sleep', '60'], {
    stdio: ['ignore', 'ignore', 'ignore', held?.fd ?? 'ignore'],
  });
  held?.[Symbol.dispose]();
  const next = tryLock(path);
  child.kill('SIGKILL');
  await child.exited;
  expect(next).toBeDefined();
  next?.[Symbol.dispose]();
});
