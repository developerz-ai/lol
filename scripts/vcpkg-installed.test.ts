import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { cpSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';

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

  /** `onRunner`: as on GitHub's runners, whatever this one is. `args` for cmake, into `build`. */
  const configure = (onRunner = false, args: readonly string[] = [], build = 'b') => {
    const { VCPKG_INSTALLED_DIR: _, GITHUB_ACTIONS: __, ...env } = process.env;
    const runner = onRunner ? { GITHUB_ACTIONS: 'true' } : {};
    const r = Bun.spawnSync(['cmake', '-B', join(dir, build), ...args, dir], {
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

  /** A toolchain file: project() runs it, and it caches the triplet, as vcpkg's own does. */
  const toolchain = (name: string, triplet: string): string => {
    const path = join(dir, name);
    mkdirSync(dirname(path), { recursive: true });
    writeFileSync(path, `set(VCPKG_TARGET_TRIPLET "${triplet}" CACHE STRING "")\n`);
    return `-DCMAKE_TOOLCHAIN_FILE=${path}`;
  };
  const arch = process.arch === 'arm64' ? 'arm64' : 'x64';
  const host = `${arch}-${process.platform === 'darwin' ? 'osx' : 'linux'}`;

  // Failure first: the second configure of a build dir named another tree, and all was compiled anew.
  test('the first configure of a build dir names the tree of every later one, and of its neighbours', () => {
    const vcpkg = toolchain('scripts/buildsystems/vcpkg.cmake', host);
    const first = configure(false, [vcpkg]);
    expect(first.tree).toStartWith(join(dir, 'cache/lol-vcpkg-installed/'));
    expect(configure()).toEqual(first);
    // Where the triplet was known from the start: the tree that build dirs in use have.
    const known = configure(false, [vcpkg, `-DVCPKG_TARGET_TRIPLET=${host}`], 'known');
    expect(known.tree).toBe(first.tree);
    const other = configure(false, [vcpkg, '-DVCPKG_TARGET_TRIPLET=riscv64-linux'], 'other');
    expect(other.tree).not.toBe(first.tree);
    expect(configure(false, [], 'other')).toEqual(other);
  });

  test("a toolchain file that is not vcpkg's may pick any triplet: the tree is its build dir's own", () => {
    const mine = toolchain('mine.cmake', 'x64-linux-musl');
    expect(configure(false, [mine]).tree).toBe('');
    expect(configure().tree).toBe('');
  });

  // Failure first: ccache goes by a header's path, so a patch to one port cost each leg every object.
  test("on a CI runner the tree is vcpkg's default, under the build dir, whatever changes", () => {
    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'one');
    expect(configure(true).tree).toBe('');
    writeFileSync(join(dir, 'vcpkg-ports/foo/a.patch'), 'two');
    expect(configure(true).tree).toBe('');
  });
});
