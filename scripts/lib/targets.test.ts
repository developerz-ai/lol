import { expect, test } from 'bun:test';
import { targetsFor, withEntryPoints } from './scope';

test("the caller's ctest args may pick any test: everything is built", () => {
  expect(targetsFor(['-R', 'embed'], true)).toBeUndefined();
});

test('module labels need only the unit binary; the fast tests also lol and the kernel bench', () => {
  expect(targetsFor(['-LE', 'slow|e2e', '-L', '^(net|store)$'], false)).toEqual(['lol_tests']);
  expect(targetsFor(['-LE', 'slow|e2e'], false)).toEqual(['lol_tests', 'lol', 'lol_bench_kernels']);
});

test('a scoped change that reaches an entry point builds its executable, so it links', () => {
  expect(withEntryPoints(['lol_tests'], ['src/main.cpp'])).toEqual(['lol_tests', 'lol']);
  expect(
    withEntryPoints(['lol_tests'], ['src/lol/cli.hpp', 'src/main.cpp', 'bench/kernels.cpp']),
  ).toEqual(['lol_tests', 'lol', 'lol_bench_kernels']);
  expect(withEntryPoints(['lol_tests', 'lol'], ['src/main.cpp'])).toEqual(['lol_tests', 'lol']);
  expect(withEntryPoints(['lol_tests'], ['src/lol/net/http.cpp'])).toEqual(['lol_tests']);
});
