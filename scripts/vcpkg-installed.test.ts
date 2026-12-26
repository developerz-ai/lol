import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { cpSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

// cmake/vcpkg_installed.cmake on a project of no language: what a build dir that is already
// configured remembers when the dependency set changes.
const project = `cmake_minimum_required(VERSION 3.28)
include(cmake/vcpkg_installed.cmake)
project(t NONE)
if(NOT DEFINED CACHE{Foo_DIR})
  set(Foo_DIR "\${VCPKG_INSTALLED_DIR}/x64/share/foo" CACHE PATH "")
endif()
set(Mine "/opt/foo" CACHE PATH "")
message(STATUS "tree \${VCPKG_INSTALLED_DIR}")
message(STATUS "foo \${Foo_DIR}")
message(STATUS "mine \${Mine}")
`;

describe('the shared vcpkg_installed tree', () => {
  let dir = '';
  beforeEach(() => {
    dir = mkdtempSync(join(tmpdir(), 'lol-vcpkg-'));
    mkdirSync(join(dir, 'cmake'));
    mkdirSync(join(dir, 'vcpkg-ports/foo'), { recursive: true });
    cpSync(
      join(import.meta.dir, '../cmake/vcpkg_installed.cmake'),
      join(dir, 'cmake/vcpkg_installed.cmake'),
    );
    writeFileSync(join(dir, 'vcpkg.json'), '{}');
    writeFileSync(join(dir, 'CMakeLists.txt'), project);
  });
  afterEach(() => rmSync(dir, { recursive: true, force: true }));

  /** `onRunner`: as on GitHub's runners, whatever this one is. */
  const configure = (onRunner = false) => {
    const { VCPKG_INSTALLED_DIR: _, GITHUB_ACTIONS: __, ...env } = process.env;
    const runner = onRunner ? { GITHUB_ACTIONS: 'true' } : {};
    const r = Bun.spawnSync(['cmake', '-B', join(dir, 'b'), dir], {
      env: { ...env, ...runner, XDG_CACHE_HOME: join(dir, 'cache') },
    });
    expect(r.exitCode, r.stderr.toString()).toBe(0);
    const said = (name: string) =>
      new RegExp(`^-- ${name} (.*)$`, 'm').exec(r.stdout.toString())?.[1] ?? '';
    return { tree: said('tree'), foo: said('foo'), mine: said('mine') };
  };

  test('a changed port moves every package with it, and nothing else', () => {
    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'one');
    const first = configure();
    expect(configure()).toEqual(first);

    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'two');
    const second = configure();
    expect(second.tree).not.toBe(first.tree);
    expect(second.foo).toBe(`${second.tree}/x64/share/foo`);
    expect(second.mine).toBe('/opt/foo');
  });

  // Failure first: ccache goes by a header's path, so a patch to one port cost each leg every object.
  test("on a CI runner the tree is vcpkg's default, under the build dir, whatever changes", () => {
    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'one');
    expect(configure(true).tree).toBe('');
    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'two');
    expect(configure(true).tree).toBe('');
  });
});
