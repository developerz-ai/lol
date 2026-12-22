import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  chmodSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { tryLock } from './lock';
import { runTmp } from './run-tmp';

describe('runTmp', () => {
  let root: string;
  let tmpfs: string;
  let disk: string;
  const roomy = { needMib: 0 };
  /** The directory runTmp makes for its runs in `base`, and what is in it. */
  const runsIn = (base: string): string => join(base, `lol-runs-${process.getuid?.()}`);
  const left = (base: string): string[] =>
    existsSync(runsIn(base)) ? readdirSync(runsIn(base)).sort() : [];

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
      expect(left(tmpfs)).toEqual([]); // the probe leaves nothing
    }
    expect(left(disk)).toEqual([]);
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
    expect(left(tmpfs)).toEqual([]);
  });

  test("a killed run's directory is swept, a live one's and one without a lock are not", async () => {
    const runs = runsIn(tmpfs);
    mkdirSync(runs, { mode: 0o700 });
    for (const name of ['00000dea', '0000011f', 'notes']) mkdirSync(join(runs, name));
    writeFileSync(join(runs, '00000dea.lock'), ''); // its run is dead: nobody holds it
    using live = tryLock(join(runs, '0000011f.lock'));
    expect(live).toBeDefined();
    {
      using tmp = await runTmp(run, { tmpfs, disk, ...roomy });
      expect(tmp.path.startsWith(`${runs}/`)).toBe(true);
    }
    expect(left(tmpfs)).toEqual(['0000011f', '0000011f.lock', 'notes']);
  });

  test("a stranger's directory survives, whatever its name: only our own parent is swept", async () => {
    const notes = [tmpfs, disk].map((base) => join(base, 'lol-run-notes', 'todo.txt'));
    for (const file of notes) {
      mkdirSync(join(file, '..'));
      writeFileSync(file, 'the only copy');
    }
    for (const needMib of [0, 2 ** 40]) {
      using tmp = await runTmp(run, { tmpfs, disk, needMib });
      expect(tmp.path.startsWith(needMib === 0 ? tmpfs : disk)).toBe(true);
    }
    expect(notes.map((file) => existsSync(file))).toEqual([true, true]);
  });

  test('a parent that is a link, or that others can write in, is refused and left alone', async () => {
    const theirs = join(root, 'theirs');
    mkdirSync(join(theirs, '00000dea'), { recursive: true, mode: 0o700 });
    writeFileSync(join(theirs, '00000dea.lock'), '');
    symlinkSync(theirs, runsIn(tmpfs));
    {
      using tmp = await runTmp(run, { tmpfs, disk, ...roomy });
      expect(tmp.where).toContain(`${runsIn(tmpfs)} is not a directory of yours alone`);
      expect(tmp.path.startsWith(`${disk}/`)).toBe(true);
    }
    chmodSync(runsIn(disk), 0o777);
    const error = await runTmp(run, { tmpfs, disk, ...roomy }).catch((e: unknown) => e);
    expect((error as ScriptExit).code).toBe(75); // nothing was graded
    expect(readdirSync(theirs).sort()).toEqual(['00000dea', '00000dea.lock']);
  });
});
