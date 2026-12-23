// cmake/same_tests.cmake, run as ctest runs it, with a script for the test binary: when what Catch2's
// discovery made is kept after a link, and when it is made again.

import { afterAll, describe, expect, test } from 'bun:test';
import {
  existsSync,
  mkdtempSync,
  readFileSync,
  rmSync,
  statSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';

const script = join(import.meta.dir, '..', 'cmake', 'same_tests.cmake');
const scratch = mkdtempSync(join(tmpdir(), 'lol-same-tests-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

interface Case {
  readonly name: string;
  readonly tags: readonly string[];
  readonly line: number;
}
const one: Case = { name: 'net: a', tags: ['net'], line: 7 };

/** A build dir whose tests were discovered from a binary that listed `before`. */
async function discovered(before: readonly Case[]) {
  const dir = mkdtempSync(join(scratch, 'build-'));
  const exe = join(dir, 'lol_tests');
  const made = join(dir, 'lol_tests-abc_tests.cmake');
  const maker = join(dir, 'lol_tests-abc_include.cmake');
  const listed = join(dir, 'lol_tests-listed.sha256');
  let clock = Date.now() / 1000 - 1000;
  /** Written at the next tick of a clock that lies in the past: what the script touches is newer. */
  const write = (path: string, text: string): void => {
    writeFileSync(path, text, { mode: 0o755 });
    clock += 10;
    utimesSync(path, clock, clock);
  };
  const link = (cases: readonly Case[], exit = 0): void => {
    const tests = cases.map((c) => ({
      name: c.name,
      tags: c.tags,
      'source-location': { filename: 'a_test.cpp', line: c.line },
    }));
    const listing = JSON.stringify({ listings: { tests } }, undefined, 1).replaceAll('": ', '" : ');
    write(exe, `#!/bin/sh\ncat <<'E'\n${listing}\nE\nexit ${exit}\n`);
  };
  /** What ctest reads before Catch2's script; is that script's work kept? */
  const kept = async (): Promise<boolean> => {
    const wrapper = join(dir, 'wrapper.cmake');
    writeFileSync(
      wrapper,
      `set(exe [==[${exe}]==])\nset(made_by_catch [==[${dir}/lol_tests-]==])\ninclude([==[${script}]==])\n`,
    );
    const r = await run(['cmake', '-P', wrapper]);
    expect(r).toMatchObject({ code: 0, stderr: '' });
    if (existsSync(listed)) utimesSync(listed, clock + 1, clock + 1);
    return statSync(made).mtimeMs > statSync(exe).mtimeMs;
  };
  write(maker, '');
  link(before);
  write(made, 'the tests');
  await kept();
  return { exe, made, maker, write, link, kept };
}

describe.skipIf(Bun.which('cmake') === null)('discovery after a link', () => {
  test('the same cases on other lines: kept', async () => {
    const b = await discovered([one]);
    b.link([{ ...one, line: 9 }]);
    expect(await b.kept()).toBe(true);
    expect(readFileSync(b.made, 'utf8')).toBe('the tests');
  });

  test('a new case, a new name or a new tag: made again', async () => {
    for (const now of [
      [one, { ...one, name: 'net: b' }],
      [{ ...one, name: 'net: b' }],
      [{ ...one, tags: ['net', 'slow'] }],
      [],
    ]) {
      const b = await discovered([one]);
      b.link(now);
      expect(await b.kept()).toBe(false);
    }
  });

  test('a configure since (another timeout), or a binary that cannot list: made again', async () => {
    const configured = await discovered([one]);
    configured.write(configured.maker, 'TIMEOUT 300');
    configured.link([one]);
    expect(await configured.kept()).toBe(false);
    const broken = await discovered([one]);
    broken.link([one], 1);
    expect(await broken.kept()).toBe(false);
  });

  test('no binary yet: nothing to do', async () => {
    const b = await discovered([one]);
    rmSync(b.exe);
    const r = await run([
      'cmake',
      '-Dexe=/nowhere/lol_tests',
      `-Dmade_by_catch=${b.exe}-none-`,
      '-P',
      script,
    ]);
    expect(r.code).toBe(0);
    expect(existsSync(`${b.exe}-none-listed.sha256`)).toBe(false);
  });
});
