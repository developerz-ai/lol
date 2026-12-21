import { afterAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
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
