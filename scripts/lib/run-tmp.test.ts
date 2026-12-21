import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  chmodSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import { fakeRunner } from './fake-runner';
import { tryLock } from './lock';
import { runTmp } from './run-tmp';

describe('runTmp', () => {
  let root: string;
  let tmpfs: string;
  let disk: string;
  const roomy = { needMib: 0 };

  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-run-tmp-test-'));
    tmpfs = join(root, 'shm');
    disk = join(root, 'disk');
    mkdirSync(tmpfs);
    mkdirSync(disk);
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  test('a mount that runs no program, or is too small, or is missing: the disk, and why', async () => {
    const noexec = fakeRunner(() => ({ code: 126 })).run;
    const cases = [
      { runner: noexec, dir: tmpfs, needMib: 0, why: 'mounted noexec' },
      { runner: run, dir: tmpfs, needMib: 2 ** 40, why: 'MiB free, 1099511627776 needed' },
      { runner: run, dir: join(root, 'none'), needMib: 0, why: 'not there' },
    ];
    for (const c of cases) {
      using tmp = await runTmp(c.runner, { tmpfs: c.dir, disk, needMib: c.needMib });
      expect(tmp.path.startsWith(`${disk}/`)).toBe(true);
      expect(tmp.where).toContain(`TMPDIR on disk, ${disk} (${c.dir}: `);
      expect(tmp.where).toContain(c.why);
      expect(readdirSync(tmpfs)).toEqual([]); // the probe leaves nothing
    }
    expect(readdirSync(disk)).toEqual([]);
  });

  test('a fit tmpfs is used: private, empty, and gone with all in it at the end', async () => {
    let path = '';
    {
      using tmp = await runTmp(run, { tmpfs, disk, ...roomy });
      path = tmp.path;
      expect(tmp.where).toBe(`TMPDIR on ${tmpfs}`);
      expect(readdirSync(path)).toEqual([]);
      // What a test killed half-way leaves: a directory nobody can list.
      mkdirSync(join(path, 'sealed'));
      writeFileSync(join(path, 'sealed', 'f'), 'x');
      chmodSync(join(path, 'sealed'), 0);
    }
    expect(existsSync(path)).toBe(false);
    expect(readdirSync(tmpfs)).toEqual([]);
  });

  test("a killed run's directory is swept, a live one's and a stranger's name are not", async () => {
    const names = ['lol-run-dead', 'lol-run-live', 'someone-else'];
    for (const name of names) mkdirSync(join(tmpfs, name));
    using live = tryLock(join(tmpfs, 'lol-run-live'));
    expect(live).toBeDefined();
    using tmp = await runTmp(run, { tmpfs, disk, ...roomy });
    const left = readdirSync(tmpfs).filter((n) => join(tmpfs, n) !== tmp.path);
    expect(left.sort()).toEqual(['lol-run-live', 'someone-else']);
  });
});
