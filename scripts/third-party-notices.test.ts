// ci/third-party-notices.sh over a made-up tree of vcpkg's: every package that is linked in has its
// licence text in what it prints, and one without a text ends the build.

import { afterAll, beforeEach, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { run } from './lib/exec';

const script = join(import.meta.dir, '..', 'ci', 'third-party-notices.sh');
const scratch = mkdtempSync(join(tmpdir(), 'lol-notices-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

const installed = join(scratch, 'installed');
const put = (path: string, text: string): void => {
  const file = join(scratch, path);
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, text);
};
/** A package as vcpkg lists it, with its text where it has one. */
const port = (name: string, version: string, files: readonly string[], text?: string): void => {
  const of = ['', `share/${name}/`, ...files].map((file) => `x64-linux/${file}`);
  put(`installed/vcpkg/info/${name}_${version}_x64-linux.list`, `${of.join('\n')}\n`);
  if (text !== undefined) put(`installed/x64-linux/share/${name}/copyright`, text);
};
const notices = (...more: string[]) => run(['sh', script, join(scratch, 'build'), ...more]);

beforeEach(() => {
  rmSync(installed, { recursive: true, force: true });
  put('build/CMakeCache.txt', `A:PATH=/x\nmd4c_DIR:PATH=${installed}/x64-linux/share/md4c\n`);
  port('md4c', '0.6.0', ['lib/libmd4c.a'], 'MIT\r\n\r\nCopyright Martin\r\n');
  port('boost-url', '1.92.0', ['include/boost/url.hpp'], 'Boost Software License\n');
  port('boost-asio', '1.92.0', ['include/boost/asio.hpp'], 'Boost Software License\n');
  port('vcpkg-cmake', '2026-11-09', []); // a tool of the build: nothing of it is shipped
});

test('each text once, under the names and versions of all it is for', async () => {
  put('musl', 'Copyright Rich\n');
  const r = await notices(`musl 1.2.5=${join(scratch, 'musl')}`);
  expect({ err: r.stderr, code: r.code }).toEqual({ err: '', code: 0 });
  const rule = '='.repeat(80);
  expect(r.stdout.split(`\n${rule}\n`).slice(1)).toEqual([
    'boost-asio 1.92.0, boost-url 1.92.0\n\nBoost Software License\n',
    'md4c 0.6.0\n\nMIT\n\nCopyright Martin\n',
    'musl 1.2.5\n\nCopyright Rich\n',
  ]);
});

test('a library without a text is red, and named: a header-only one, and one from elsewhere', async () => {
  port('newcomer', '1.0', ['include/newcomer.h']);
  expect(await notices()).toMatchObject({
    code: 1,
    stdout: '',
    stderr: expect.stringContaining('newcomer has no licence text'),
  });
  port('newcomer', '1.0', ['include/newcomer.h'], 'MIT\n');
  expect((await notices()).code).toBe(0);
  const gone = await notices(`musl 1.2.5=${join(scratch, 'gone')}`);
  expect(gone).toMatchObject({ code: 1, stdout: '' });
  expect(gone.stderr).toContain('musl 1.2.5 has no licence text');
});

test('a build directory that is none is red, not a list of nothing', async () => {
  put('build/CMakeCache.txt', 'A:PATH=/x\n');
  expect(await notices()).toMatchObject({ code: 1, stdout: '' });
  put('build/CMakeCache.txt', `md4c_DIR:PATH=${scratch}/nowhere/x64-linux/share/md4c\n`);
  expect(await notices()).toMatchObject({ code: 1, stdout: '' });
});
